// Domain: site-data-transfer
// @spec 拠点間のデータ移行 (data-export / data-import)
#include "app/site_data.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <climits>
#include <csignal>
#include <cstring>
#include <memory>
#include <regex>
#include <set>
#include <thread>

#include <fcntl.h>
#include <libpq-fe.h>
#include <openssl/evp.h>
#include <poll.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "core/integer.hpp"
#include "core/log.hpp"
#include "core/time.hpp"
#include "io/pg.hpp"
#include "lapilli/text.hpp"

extern char** environ; // NOLINT(readability-redundant-declaration): 宣言が無い libc でも子プロセスへ環境を渡す (§C9.4)

namespace cr::app::site_data {

namespace {

const std::string magic = "CERNERE-DATA-BUNDLE\n";
constexpr std::size_t max_preamble = 1024 * 1024;
constexpr std::int64_t max_count = 9'007'199'254'740'991; // Number.MAX_SAFE_INTEGER
/** Excubitor は 15 分で止めるので、後始末の分を残す。 */
constexpr auto tool_budget = std::chrono::minutes(13);

bool matches(const std::string& value, const char* shape) { return std::regex_match(value, std::regex(shape)); }

/** DB の名前は DDL に入るので、小文字の識別子だけを通す。 */
std::string database_name(const std::string& name) {
	if (name.size() > 63 || !matches(name, "[a-z_][a-z0-9_]*")) throw SiteDataError("invalid_config", "database name must be a lowercase identifier");
	return name;
}
std::string quoted(const std::string& name) { return "\"" + database_name(name) + "\""; }

bool is_label(const Json& value) {
	if (!value.is_string()) return false;
	const auto& text = value.get_ref<const std::string&>();
	return !text.empty() && lapilli::text::js_length(text) <= 256 && std::none_of(text.begin(), text.end(), [](unsigned char c) { return c < 0x20; });
}
bool is_count(const Json& value) { return value.is_number_integer() && value >= 0 && value <= max_count; }

// ── ファイル ──

struct Descriptor {
	int fd = -1;
	explicit Descriptor(int fd) : fd(fd) {}
	~Descriptor() {
		if (fd >= 0) ::close(fd);
	}
	Descriptor(const Descriptor&) = delete;
	Descriptor& operator=(const Descriptor&) = delete;
};

[[noreturn]] void broken_file() { throw SiteDataError("file_failed", std::strerror(errno)); }

void require_absent(const std::string& path) {
	struct stat info {};
	if (::lstat(path.c_str(), &info) == 0) throw SiteDataError("output_exists");
	if (errno != ENOENT) throw SiteDataError("output_exists", "output path is not accessible");
}

/** 新しいファイルを作る。DB の中身が入るので、本人だけが読める。 */
int create_file(const std::string& path) {
	const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	if (fd < 0 && errno == EEXIST) throw SiteDataError("output_exists");
	if (fd < 0) broken_file();
	return fd;
}

void write_all(int fd, std::string_view bytes) {
	while (!bytes.empty()) {
		const auto n = ::write(fd, bytes.data(), bytes.size());
		if (n < 0 && errno == EINTR) continue;
		if (n < 0) broken_file();
		bytes.remove_prefix(static_cast<std::size_t>(n));
	}
}

/** offset から終わりまでを順に渡す。 */
void read_file(const std::string& path, std::int64_t offset, const std::function<void(std::string_view)>& each) {
	const Descriptor file(::open(path.c_str(), O_RDONLY | O_CLOEXEC));
	if (file.fd < 0 || ::lseek(file.fd, offset, SEEK_SET) < 0) broken_file();
	std::vector<char> buffer(256 * 1024);
	while (true) {
		const auto n = ::read(file.fd, buffer.data(), buffer.size());
		if (n < 0 && errno == EINTR) continue;
		if (n < 0) broken_file();
		if (n == 0) return;
		each({buffer.data(), static_cast<std::size_t>(n)});
	}
}

struct Digest {
	std::string sha256;
	std::int64_t bytes = 0;
};
/** 順に渡された中身の sha256 と長さ。 */
class Hasher {
public:
	Hasher() {
		if (!hash_ || EVP_DigestInit_ex(hash_.get(), EVP_sha256(), nullptr) != 1) throw std::runtime_error("sha256 is not available");
	}
	void add(std::string_view bytes) {
		EVP_DigestUpdate(hash_.get(), bytes.data(), bytes.size());
		bytes_ += static_cast<std::int64_t>(bytes.size());
	}
	Digest finish() {
		std::array<unsigned char, EVP_MAX_MD_SIZE> raw{};
		unsigned length = 0;
		EVP_DigestFinal_ex(hash_.get(), raw.data(), &length);
		Digest out;
		out.bytes = bytes_;
		for (unsigned i = 0; i < length; ++i) {
			constexpr std::string_view digits = "0123456789abcdef";
			out.sha256 += digits[raw.at(i) >> 4U];
			out.sha256 += digits[raw.at(i) & 15U];
		}
		return out;
	}

private:
	std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> hash_{EVP_MD_CTX_new(), &EVP_MD_CTX_free};
	std::int64_t bytes_ = 0;
};
Digest digest_file(const std::string& path, std::int64_t offset = 0) {
	Hasher hasher;
	read_file(path, offset, [&hasher](std::string_view bytes) { hasher.add(bytes); });
	return hasher.finish();
}

/** 見出しと、dump の始まる位置。 */
std::pair<Json, std::int64_t> read_preamble(const std::string& path) {
	const SiteDataError foreign("bundle_invalid", "not a Cernere data bundle");
	const Descriptor file(::open(path.c_str(), O_RDONLY | O_CLOEXEC));
	if (file.fd < 0) broken_file();
	std::string text(max_preamble, '\0');
	std::size_t size = 0;
	while (size < text.size()) {
		const auto n = ::read(file.fd, text.data() + size, text.size() - size);
		if (n < 0 && errno == EINTR) continue;
		if (n < 0) broken_file();
		if (n == 0) break;
		size += static_cast<std::size_t>(n);
	}
	text.resize(size);
	const auto end = text.starts_with(magic) ? text.find('\n', magic.size()) : std::string::npos;
	if (end == std::string::npos) throw foreign;
	auto header = lapilli::json::try_parse(text.substr(magic.size(), end - magic.size()));
	if (!header) throw SiteDataError("bundle_invalid", "header is not JSON");
	return {std::move(*header), static_cast<std::int64_t>(end + 1)};
}

// ── 道具の実行 ──

std::atomic<pid_t> running = 0; // 動かしている道具 (無ければ 0)
static_assert(std::atomic<pid_t>::is_always_lock_free && std::atomic<bool>::is_always_lock_free, "signal の中で読み書きする");
std::atomic<bool> undoable = false;	 // 途中で止められたら後始末の要る手順の中か
std::atomic<bool> interrupted = false; // その手順の間に、止めるように言われたか

/** 書き出しと取り込みの間は、止められても後始末をしてから終わる。 */
class Undoable {
public:
	Undoable() {
		interrupted = false;
		undoable = true;
	}
	Undoable(const Undoable&) = delete;
	Undoable& operator=(const Undoable&) = delete;
	~Undoable() { undoable = false; }
};
void stop_if_interrupted() {
	if (interrupted) throw SiteDataError("interrupted");
}

std::string without(std::string text, const std::string& secret) {
	if (secret.empty()) return text;
	for (std::size_t at = 0; (at = text.find(secret, at)) != std::string::npos; at += 3) text.replace(at, secret.size(), "***");
	return text;
}

/** シェルを通さずに動かし、終わるまで待つ。in / out は子の標準入力・標準出力 (-1 なら無し)。 */
void run_tool(const Invocation& call, int in, int out, std::chrono::steady_clock::time_point deadline, const std::string& secret) {
	const auto name = call.command[0].substr(call.command[0].rfind('/') + 1);
	if (std::chrono::steady_clock::now() >= deadline) throw SiteDataError("tool_timeout", name);
	std::array<int, 2> ends{};
	if (::pipe2(ends.data(), O_CLOEXEC) != 0) broken_file();
	const Descriptor errors(ends[0]);
	auto child_errors = std::make_unique<Descriptor>(ends[1]);

	std::vector<std::string> environment;
	for (char** entry = environ; *entry != nullptr; ++entry) {
		const std::string text = *entry;
		if (std::none_of(call.env.begin(), call.env.end(), [&](const auto& added) { return text.starts_with(added.first + "="); })) environment.push_back(text);
	}
	for (const auto& [key, value] : call.env) environment.push_back(key + "=" + value);
	const auto pointers = [](const std::vector<std::string>& values) {
		std::vector<char*> list;
		for (const auto& value : values) list.push_back(const_cast<char*>(value.c_str())); // NOLINT(cppcoreguidelines-pro-type-const-cast): posix_spawn の argv は char* で受けるが書き換えない (§C9.4)
		list.push_back(nullptr);
		return list;
	};
	const auto argv = pointers(call.command), envp = pointers(environment);
	posix_spawn_file_actions_t actions;
	posix_spawn_file_actions_init(&actions);
	if (in >= 0) {
		posix_spawn_file_actions_adddup2(&actions, in, STDIN_FILENO);
	} else {
		posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
	}
	if (out >= 0) {
		posix_spawn_file_actions_adddup2(&actions, out, STDOUT_FILENO);
	} else {
		posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
	}
	posix_spawn_file_actions_adddup2(&actions, child_errors->fd, STDERR_FILENO);
	pid_t pid = 0;
	const int started = ::posix_spawnp(&pid, argv[0], &actions, nullptr, argv.data(), envp.data());
	posix_spawn_file_actions_destroy(&actions);
	child_errors.reset();
	if (started != 0) throw SiteDataError("tool_failed", name + " could not be started");
	running = pid;

	std::string tail;
	bool timed_out = false;
	while (true) {
		const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
		if (left <= 0 && !timed_out) {
			timed_out = true;
			::kill(pid, SIGKILL);
		}
		pollfd waiting{errors.fd, POLLIN, 0};
		if (interrupted) ::kill(pid, SIGKILL); // 起動と記録の間に止められた分も、次の見回りで止める
		const int ready = ::poll(&waiting, 1, timed_out ? 1000 : static_cast<int>(std::clamp<std::int64_t>(left, 1, 1000)));
		if (ready < 0 && errno != EINTR) break;
		if (ready == 0 && timed_out) break; // 孫が標準エラーを持ったままでも待ち続けない
		if (ready <= 0) continue;
		std::array<char, 4096> buffer{};
		const auto n = ::read(errors.fd, buffer.data(), buffer.size());
		if (n < 0 && errno == EINTR) continue;
		if (n <= 0) break;
		tail.append(buffer.data(), static_cast<std::size_t>(n));
		if (tail.size() > 2048) tail.erase(0, tail.size() - 2048);
	}
	int status = 0;
	while (true) {
		// 標準エラーを先に閉じた道具も、期限を過ぎたら止める。
		const auto done = ::waitpid(pid, &status, timed_out ? 0 : WNOHANG);
		if (done == pid || (done < 0 && errno != EINTR)) break;
		if (done == 0 && std::chrono::steady_clock::now() >= deadline) {
			timed_out = true;
			::kill(pid, SIGKILL);
		} else if (done == 0) {
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
		}
	}
	running = 0;
	stop_if_interrupted();
	if (timed_out) throw SiteDataError("tool_timeout", name);
	if (WIFEXITED(status) && WEXITSTATUS(status) == 0) return;
	const auto shown = lapilli::text::js_trim(without(tail, secret));
	if (!shown.empty()) core::log::error("[site-data] " + name + " stderr (tail):\n" + shown);
	throw SiteDataError("tool_failed", name + " exit " + (WIFEXITED(status) ? std::to_string(WEXITSTATUS(status)) : "signal"));
}

} // namespace

namespace {

/** 失敗した段に、外へ見せる理由の名前を付ける。 */
std::string failure_kind(const std::string& code) {
	if (code == "sha256_mismatch" || code == "dump_sha256_mismatch") return "checksum-mismatch";
	if (code == "service_mismatch" || code == "format_unsupported") return "bundle-invalid";
	std::string kind = code;
	std::replace(kind.begin(), kind.end(), '_', '-');
	return kind;
}

/** 今の段を、止められたか失敗したかで終える。 */
void end_stage(core::StepSequence& stages, const core::Steps& steps, const std::exception& error, core::StepEffect effect = core::StepEffect::none) {
	if (steps.stopping()) {
		stages.stop(effect);
		return;
	}
	auto failure = operators::step_failure(error, stages.current());
	failure.effect = effect;
	stages.fail(failure);
}

} // namespace

SiteDataError::SiteDataError(const std::string& code, const std::string& detail)
    : ToolError("site-data: " + code + (detail.empty() ? "" : " (" + detail + ")"), failure_kind(code)) {}

// ── 接続先と設定 ────────────────────────────────────────────

std::string Target::conninfo_for(const std::string& other) const {
	return conninfo + " dbname='" + database_name(other) + "'"; // 後に書いたものが使われる
}

Target parse_target(const std::string& url) {
	// URL にはパスワードが入るので、libpq の文言は出さない。
	const SiteDataError invalid("invalid_config", "DATABASE_URL must be a postgres:// URL");
	if (!url.starts_with("postgres://") && !url.starts_with("postgresql://")) throw invalid;
	char* message = nullptr;
	const std::unique_ptr<PQconninfoOption, decltype(&PQconninfoFree)> options(PQconninfoParse(url.c_str(), &message), &PQconninfoFree);
	if (message != nullptr) PQfreemem(message);
	if (!options) throw invalid;
	Target out;
	for (const auto* option = options.get(); option->keyword != nullptr; ++option) {
		if (option->val == nullptr) continue;
		const std::string key = option->keyword, value = option->val;
		if (key == "host") out.host = value;
		if (key == "user") out.user = value;
		if (key == "password") out.password = value;
		if (key == "dbname") out.database = value;
		if (key == "port") out.port = value.size() <= 5 && matches(value, "[0-9]+") ? core::require_integer<int>(value) : 0;
		if (key == "sslmode") out.ssl_mode = value;
		std::string escaped;
		for (const char c : value) {
			if (c == '\'' || c == '\\') escaped += '\\';
			escaped += c;
		}
		out.conninfo += (out.conninfo.empty() ? "" : " ") + key + "='" + escaped + "'";
	}
	if (out.host.empty() || out.user.empty()) throw SiteDataError("invalid_config", "DATABASE_URL needs host and user");
	if (out.port < 1 || out.port > 65535) throw invalid;
	database_name(out.database);
	return out;
}

Tools read_tools(const core::EnvSource& env) {
	const auto invalid = [](const std::string& field) { return SiteDataError("invalid_config", "dataTransfer." + field); };
	Json section = Json::object();
	if (const auto text = lapilli::text::js_trim(env("EXCUBITOR_SERVICE_CONFIG_JSON").value_or("")); !text.empty()) {
		const auto parsed = lapilli::json::try_parse(text);
		if (!parsed) throw SiteDataError("invalid_config", "EXCUBITOR_SERVICE_CONFIG_JSON is not JSON");
		if (parsed->is_object() && parsed->contains("dataTransfer")) section = parsed->at("dataTransfer");
		if (!section.is_object()) throw invalid("");
	}
	// 環境変数が設定より優先。無い・null・空は、書いていないのと同じ。
	const auto value = [&](const char* name, const char* field) -> std::optional<std::string> {
		if (auto given = lapilli::text::js_trim(env(name).value_or("")); !given.empty()) return given;
		if (!section.contains(field)) return std::nullopt;
		const auto& raw = section.at(field);
		if (raw.is_null() || raw == "") return std::nullopt;
		if (std::string_view(field) == "port" && raw.is_number_integer()) return raw.dump();
		if (!raw.is_string()) throw invalid(field);
		return raw.get<std::string>();
	};
	const auto checked = [&](const char* name, const char* field, const char* shape) {
		auto found = value(name, field);
		if (found && !matches(*found, shape)) throw invalid(field);
		return found;
	};
	const auto bin_dir = value("CERNERE_PG_BIN_DIR", "pgBinDir");
	// Excubitor はこの道具に設定を渡さないので、既定は正本の拠点 (cernere-postgres の中に道具がある) に合わせる。
	const auto mode = value("CERNERE_PG_TOOLS", "pgTools").value_or(bin_dir ? "host" : "docker");
	Tools out;
	if (mode == "host") {
		if (bin_dir && !bin_dir->starts_with('/')) throw invalid("pgBinDir");
		out.bin_dir = bin_dir.value_or("");
		return out;
	}
	if (mode != "docker") throw invalid("pgTools");
	out.docker = checked("CERNERE_PG_DOCKER", "docker", "/.*|[A-Za-z0-9_.-]+").value_or("docker");
	out.container = checked("CERNERE_PG_CONTAINER", "container", "[A-Za-z0-9][A-Za-z0-9_.-]{0,127}").value_or("cernere-postgres");
	out.host = checked("CERNERE_PG_CONTAINER_HOST", "host", "[A-Za-z0-9.:_-]{1,253}");
	if (const auto port = checked("CERNERE_PG_CONTAINER_PORT", "port", "[0-9]{1,5}")) {
		out.port = core::require_integer<int>(*port);
		if (*out.port < 1 || *out.port > 65535) throw invalid("port");
	}
	return out;
}

Invocation invocation(const std::string& tool, const Tools& tools, const Target& target, const std::string& database) {
	Invocation out;
	out.env = {{"PGPASSWORD", target.password}};
	if (target.ssl_mode) out.env.emplace_back("PGSSLMODE", *target.ssl_mode);
	const bool host = tools.docker.empty();
	if (host) {
		out.command = {tools.bin_dir.empty() ? tool : tools.bin_dir + "/" + tool};
	} else {
		out.command = {tools.docker, "exec", "-i"};
		// 値の無い -e は、docker 自身の環境変数の値を中へ渡す (引数に値を載せない)。
		for (const auto& [name, value] : out.env) out.command.insert(out.command.end(), {"-e", name});
		out.command.insert(out.command.end(), {tools.container, tool});
	}
	out.command.emplace_back("--format=custom");
	// 復元したものは、移行先の接続の役割が持つ。移行元の所有者と権限は写さない。
	if (tool == "pg_restore") out.command.insert(out.command.end(), {"--no-owner", "--no-privileges", "--role=" + target.user, "--exit-on-error"});
	out.command.insert(out.command.end(), {"--host", host ? target.host : tools.host.value_or(target.host), "--port", std::to_string(host ? target.port : tools.port.value_or(target.port)),
	                                       "--username", target.user, "--dbname", database, "--no-password"});
	return out;
}

// ── 形式 ────────────────────────────────────────────────────

std::string differences(const RowCounts& expected, const RowCounts& actual) {
	std::set<std::string> tables;
	for (const auto& [name, count] : expected) tables.insert(name);
	for (const auto& [name, count] : actual) tables.insert(name);
	const auto shown = [](const RowCounts& counts, const std::string& name) { return counts.contains(name) ? std::to_string(counts.at(name)) : std::string("absent"); };
	std::vector<std::string> parts;
	std::size_t more = 0;
	for (const auto& name : tables) {
		const auto before = shown(expected, name), after = shown(actual, name);
		if (before == after) continue;
		if (parts.size() < 5) {
			parts.push_back(name + ": " + before + " -> " + after);
		} else {
			++more;
		}
	}
	return lapilli::text::js_join(parts, ", ") + (more == 0 ? "" : ", +" + std::to_string(more) + " more");
}

std::string backup_name(const std::string& database, std::int64_t now_ms) {
	std::string stamp;
	for (const char c : core::to_iso8601(now_ms).substr(0, 19)) {
		if (c != '-' && c != ':') stamp += c == 'T' ? '_' : c;
	}
	return database_name(database_name(database) + "_backup_" + stamp);
}

Json build_header(const Header& h) {
	Json tables = Json::object();
	bool sound = is_label(h.server_version) && is_label(h.database) && matches(h.dump_sha256, "[0-9a-f]{64}") && is_count(h.dump_bytes);
	for (const auto& [name, count] : h.tables) {
		sound = sound && is_label(name) && is_count(count);
		tables[name] = count;
	}
	if (!sound) throw SiteDataError("bundle_invalid", "header input");
	return Json{{"service", "cernere"},
	            {"formatVersion", 1},
	            {"createdAt", core::to_iso8601(h.created_at)},
	            {"postgres", Json{{"serverVersion", h.server_version}, {"database", h.database}}},
	            {"tables", std::move(tables)},
	            {"dump", Json{{"format", "pg_dump-custom"}, {"sha256", h.dump_sha256}, {"bytes", h.dump_bytes}}},
	            {"excluded", Json::array({"redis"})}};
}

Header validate_header(const Json& value) {
	if (!value.is_object()) throw SiteDataError("bundle_invalid", "header is not an object");
	const auto at = [](const Json& from, const char* key) -> const Json& {
		static const Json none;
		return from.is_object() && from.contains(key) ? from.at(key) : none;
	};
	if (at(value, "service") != "cernere") throw SiteDataError("service_mismatch");
	if (at(value, "formatVersion") != 1) throw SiteDataError("format_unsupported");
	const auto &postgres = at(value, "postgres"), &dump = at(value, "dump"), &tables = at(value, "tables"), &excluded = at(value, "excluded"), &created = at(value, "createdAt"),
	           &digest = at(dump, "sha256");
	const auto time = created.is_string() ? core::parse_iso8601(created.get<std::string>()) : std::nullopt;
	const bool sound = time && is_label(at(postgres, "serverVersion")) && is_label(at(postgres, "database")) && tables.is_object() && at(dump, "format") == "pg_dump-custom" &&
	                   digest.is_string() && matches(digest.get<std::string>(), "[0-9a-f]{64}") && is_count(at(dump, "bytes")) && excluded.is_array() &&
	                   std::all_of(excluded.begin(), excluded.end(), is_label);
	if (!sound) throw SiteDataError("bundle_invalid", "header fields");
	Header out{*time, postgres.at("serverVersion").get<std::string>(), postgres.at("database").get<std::string>(), {}, digest.get<std::string>(), dump.at("bytes").get<std::int64_t>()};
	for (const auto& [name, count] : tables.items()) {
		if (!is_label(name) || !is_count(count)) throw SiteDataError("bundle_invalid", "header fields");
		out.tables[name] = count.get<std::int64_t>();
	}
	return out;
}

// ── 手順 ────────────────────────────────────────────────────

Exported export_data(const std::string& output, const Site& site, core::Steps& steps) {
	core::StepSequence stages(steps, steps.root(), {"check-output", "count-before", "dump", "count-after", "write-bundle"});
	const auto work = output + ".pgdump.partial";
	try {
		stages.next();
		require_absent(output);
		require_absent(work);
		const Undoable guard;
		struct Cleanup {
			const std::string& path;
			bool armed = true;
			~Cleanup() {
				if (armed) ::unlink(path.c_str());
			}
		};
		const Cleanup partial{work};
		stages.next();
		Header header{site.now(), {}, site.database, site.row_counts(site.database), {}, 0};
		header.server_version = site.server_version();
		stages.next(Json{{"tables", header.tables.size()}});
		site.dump_to(work);
		stop_if_interrupted();
		stages.next();
		// 前後で行数が違えば、まだ誰かが書いている。
		if (const auto changed = differences(header.tables, site.row_counts(site.database)); !changed.empty()) throw SiteDataError("database_changed", changed);
		stages.next();
		const auto digest = digest_file(work);
		header.dump_sha256 = digest.sha256;
		header.dump_bytes = digest.bytes;
		const auto line = magic + lapilli::json::stringify(build_header(header)) + "\n";
		const Descriptor file(create_file(output));
		Cleanup broken{output};
		Hasher whole;
		const auto append = [&](std::string_view bytes) {
			write_all(file.fd, bytes);
			whole.add(bytes);
		};
		append(line);
		read_file(work, 0, append);
		if (::fsync(file.fd) != 0) broken_file();
		stop_if_interrupted();
		broken.armed = false;
		const auto bundle = whole.finish();
		stages.finish(Json{{"bytes", bundle.bytes}, {"sha256", bundle.sha256}}, core::StepEffect::committed);
		return {header.tables.size(), digest.bytes, bundle.bytes, bundle.sha256};
	} catch (const std::exception& error) {
		end_stage(stages, steps, error);
		throw;
	}
}

namespace {

struct Bundle {
	Header header;
	std::int64_t dump_offset = 0;
};
Bundle verify_bundle(const std::string& input, const std::string& sha256) {
	struct stat info {};
	if (::lstat(input.c_str(), &info) != 0 || !S_ISREG(info.st_mode)) throw SiteDataError("input_invalid", "input must be an existing regular file");
	if (digest_file(input).sha256 != sha256) throw SiteDataError("sha256_mismatch");
	const auto [raw, offset] = read_preamble(input);
	Bundle out{validate_header(raw), offset};
	const auto dump = digest_file(input, offset);
	if (dump.sha256 != out.header.dump_sha256 || dump.bytes != out.header.dump_bytes) throw SiteDataError("dump_sha256_mismatch");
	return out;
}

/** 今の DB を残して、同じ名前の DB に復元する。失敗したら元に戻し、戻せなければ rollback_failed。 */
Imported replace_database(const std::string& input, const Bundle& bundle, const Site& site, core::Steps& steps, const std::string& parent) {
	const auto& name = site.database;
	core::StepSequence stages(steps, parent, {"set-aside", "restore", "count"});
	const Undoable guard;
	Imported out;
	out.tables = bundle.header.tables.size();
	bool renamed = false, created = false;
	// 残ったものは親の段 (replace) が知らせる。失敗したら元に戻すので、中の段は none とする。
	try {
		stages.next();
		if (site.exists(name)) {
			out.backup = backup_name(name, site.now());
			if (site.exists(*out.backup)) throw SiteDataError("restore_failed", "backup name already in use");
			site.rename(name, *out.backup);
			renamed = true;
		}
		stop_if_interrupted();
		stages.next(Json{{"backup", out.backup ? Json(*out.backup) : Json(nullptr)}});
		site.create(name);
		created = true;
		stop_if_interrupted();
		site.restore_from(name, input, bundle.dump_offset);
		stop_if_interrupted();
		stages.next();
		if (const auto wrong = differences(bundle.header.tables, site.row_counts(name)); !wrong.empty()) throw SiteDataError("row_count_mismatch", wrong);
		stages.finish(Json{{"tables", out.tables}});
		return out;
	} catch (const std::exception& error) {
		end_stage(stages, steps, error);
		try {
			if (created) site.drop(name);
			if (renamed) site.rename(*out.backup, name);
		} catch (const std::exception&) {
			throw SiteDataError("rollback_failed", out.backup ? "previous data is preserved as " + *out.backup : "restored database left in place");
		}
		throw;
	}
}

} // namespace

Imported import_data(const std::string& input, const std::string& sha256, const Site& site, core::Steps& steps) {
	core::StepSequence stages(steps, steps.root(), {"verify-input", "replace"});
	try {
		stages.next();
		// 中身の確かめを全部済ませてから、DB に触れる。
		const auto bundle = verify_bundle(input, sha256);
		stages.next(Json{{"tables", bundle.header.tables.size()}, {"bytes", bundle.header.dump_bytes}});
		auto out = replace_database(input, bundle, site, steps, stages.unit());
		stages.finish(Json{{"backup", out.backup ? Json(*out.backup) : Json(nullptr)}}, core::StepEffect::committed);
		return out;
	} catch (const std::exception& error) {
		const auto* known = dynamic_cast<const SiteDataError*>(&error);
		if (known != nullptr && known->kind() == "rollback-failed") {
			end_stage(stages, steps, error, core::StepEffect::partial);
		} else if (stages.current() == "replace") {
			stages.finish(); // 理由は中の段が持つ。元に戻したので、残ったものは無い
		} else {
			end_stage(stages, steps, error);
		}
		throw;
	}
}

Site make_site(const core::EnvSource& env) {
	const auto url = lapilli::text::js_trim(env("DATABASE_URL").value_or(""));
	if (url.empty()) throw SiteDataError("invalid_config", "DATABASE_URL is not set");
	const auto target = parse_target(url);
	const auto tools = read_tools(env);
	const auto deadline = std::chrono::steady_clock::now() + tool_budget;
	// 残った接続は名前の変更と削除を妨げるので、使うたびに繋いで切る。
	const auto connected = [target](const std::string& database, const std::function<void(io::Database&)>& work) {
		io::PgPoolOptions options;
		options.max_connections = 1;
		options.connect_timeout_sec = 15;
		options.statement_timeout_ms = static_cast<int>(std::chrono::milliseconds(tool_budget).count());
		io::PgPool db(target.conninfo_for(database), options);
		work(db);
	};
	const auto maintain = [connected](const std::string& statement) { connected("postgres", [&](io::Database& db) { db.query(statement); }); };
	Site site;
	site.database = target.database;
	site.server_version = [connected] {
		std::string out;
		connected("postgres", [&](io::Database& db) { out = *db.query("SHOW server_version").rows[0][0]; });
		return out;
	};
	site.row_counts = [connected](const std::string& database) {
		RowCounts out;
		connected(database, [&](io::Database& db) {
			const auto tables = db.query("SELECT table_schema || '.' || table_name, format('%I.%I', table_schema, table_name) FROM information_schema.tables "
			                             "WHERE table_type = 'BASE TABLE' AND table_schema NOT IN ('pg_catalog', 'information_schema') AND table_schema NOT LIKE 'pg_toast%'");
			for (const auto& table : tables.rows) out[*table[0]] = core::require_integer<std::int64_t>(*db.query("SELECT count(*)::text FROM " + *table[1]).rows[0][0]);
		});
		return out;
	};
	site.exists = [connected](const std::string& name) {
		bool found = false;
		connected("postgres", [&](io::Database& db) { found = !db.query("SELECT 1 FROM pg_database WHERE datname = $1", {name}).empty(); });
		return found;
	};
	site.rename = [maintain](const std::string& from, const std::string& to) { maintain("ALTER DATABASE " + quoted(from) + " RENAME TO " + quoted(to)); };
	site.create = [maintain](const std::string& name) { maintain("CREATE DATABASE " + quoted(name)); };
	// 消すのは自分で作りかけた DB だけ。止めた pg_restore の接続が残っていても消す。
	site.drop = [maintain](const std::string& name) { maintain("DROP DATABASE IF EXISTS " + quoted(name) + " WITH (FORCE)"); };
	site.dump_to = [=](const std::string& path) {
		const Descriptor file(create_file(path));
		run_tool(invocation("pg_dump", tools, target, target.database), -1, file.fd, deadline, target.password);
	};
	site.restore_from = [=](const std::string& database, const std::string& path, std::int64_t offset) {
		const Descriptor file(::open(path.c_str(), O_RDONLY | O_CLOEXEC));
		if (file.fd < 0 || ::lseek(file.fd, offset, SEEK_SET) < 0) broken_file();
		run_tool(invocation("pg_restore", tools, target, database), file.fd, -1, deadline, target.password);
	};
	site.now = core::now_ms;
	return site;
}

void request_stop() {
	if (!undoable) return; // まだ始めていないか、もう終わった
	interrupted = true;
	if (const pid_t pid = running; pid > 0) ::kill(pid, SIGKILL);
}

void stop_tools_on_signal() {
	struct sigaction action {};
	action.sa_handler = [](int) {
		if (const pid_t pid = running; pid > 0) ::kill(pid, SIGKILL);
		if (undoable && !interrupted.exchange(true)) return; // 手順の側が、後始末をしてから終わる
		constexpr std::string_view line = "[site-data] interrupted\n";
		[[maybe_unused]] const auto written = ::write(STDERR_FILENO, line.data(), line.size());
		::_exit(1);
	};
	sigemptyset(&action.sa_mask);
	::sigaction(SIGINT, &action, nullptr);
	::sigaction(SIGTERM, &action, nullptr);
}

} // namespace cr::app::site_data
