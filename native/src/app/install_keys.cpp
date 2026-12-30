// Domain: configuration-secrets
// New Linux installations only. Never put key material in argv, the environment, DB parameters or diagnostics.
#include "app/install_keys.hpp"

#include <cerrno>
#include <fcntl.h>
#include <map>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include "app/oidc_keys.hpp"
#include "core/paseto.hpp"
#include "lapilli/crypto.hpp"

namespace cr::app {
namespace {

using namespace lapilli::crypto;
constexpr char filename[] = "cernere-root-v1";
constexpr std::size_t seed_size = 32;

[[noreturn]] void reject() {
	throw core::ConfigError("Cernere key initialization refused; verify the installation, permissions and original key backup");
}

struct Fd {
	explicit Fd(int value) : fd(value) {}
	~Fd() { if (fd >= 0) ::close(fd); }
	Fd(const Fd&) = delete;
	Fd& operator=(const Fd&) = delete;
	int fd;
};

void validate(int fd, bool directory) {
	struct stat st{};
	if (fd < 0 || ::fstat(fd, &st) != 0 || st.st_uid != ::geteuid()) reject();
	if (directory) {
		if (!S_ISDIR(st.st_mode) || (st.st_mode & 07777) != 0700) reject();
	} else if (!S_ISREG(st.st_mode) || st.st_nlink != 1 || (st.st_mode & 07777) != 0600 || st.st_size != 64) {
		reject();
	}
}

int directory(const core::EnvSource& env) {
	const auto path = env("CERNERE_KEY_DIR").value_or("");
	if (path.empty() || path.front() != '/' || path.back() == '/') reject();
	return ::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
}

std::string read_seed(int dir) {
	const Fd file(::openat(dir, filename, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
	validate(file.fd, false);
	std::string record(64, '\0');
	if (::read(file.fd, record.data(), record.size()) != 64) reject();
	auto seed = record.substr(0, seed_size);
	if (record.substr(seed_size) != sha256_raw(seed)) reject();
	return seed;
}

void publish(int dir, const std::string& seed) {
	// Never replace an existing name. A crash before publication leaves no readable partial file.
	const auto record = seed + sha256_raw(seed);
	const auto tmp = ".pending-" + random_hex(16);
	const Fd file(::openat(dir, tmp.c_str(), O_WRONLY | O_CLOEXEC | O_CREAT | O_EXCL | O_NOFOLLOW, 0600));
	if (file.fd < 0) reject();
	const bool ready = ::fchmod(file.fd, 0600) == 0 && ::write(file.fd, record.data(), record.size()) == 64 &&
	                   ::fsync(file.fd) == 0 && ::linkat(dir, tmp.c_str(), dir, filename, 0) == 0;
	if (::unlinkat(dir, tmp.c_str(), 0) != 0 || !ready || ::fsync(dir) != 0) reject();
}

Config local_config(const core::EnvSource& env, const std::string& seed) {
	const auto derive = [&](const std::string& name) { return hmac_sha256(seed, "cernere/install/v1/" + name); };
	const auto signing = derive("paseto-ed25519");
	const auto pub = core::paseto::ed25519_public_from_seed(signing);
	const std::map<std::string, std::string> keys{
	    {"JWT_SECRET", to_hex(derive("jwt"))}, {"CERNERE_SECRET_KEY", base64_encode(derive("secret-box"))},
	    {"CERNERE_AUTH_SESSION_KEY", base64url_encode(derive("device"))}, {"CERNERE_AUTH_SESSION_KEY_ID", "device-1"},
	    {"CERNERE_RECOVERY_CODE_KEY", base64url_encode(derive("recovery"))}, {"CERNERE_RECOVERY_CODE_KEY_ID", "recovery-1"},
	    {"CERNERE_PASETO_KID", "v1"}, {"CERNERE_PASETO_SECRET_KEY", base64_encode(signing + pub)}, {"CERNERE_PASETO_PUBLIC_KEY", base64_encode(pub)}};
	for (const auto& entry : keys) if (env(entry.first)) reject();
	for (const auto* name : {"CERNERE_PASETO_PREVIOUS_PUBLIC_KEYS", "CERNERE_OIDC_PRIVATE_KEY", "CERNERE_OIDC_KID", "CERNERE_OIDC_PREVIOUS_PUBLIC_KEYS"})
		if (env(name)) reject();
	auto config = load_config([&](const std::string& name) -> std::optional<std::string> {
		const auto it = keys.find(name);
		return it == keys.end() ? env(name) : std::optional(it->second);
	});
	// The encrypted current RSA key binds this root to its database. Local mode requires DB-backed OIDC.
	if (!config.oidc_keys.enabled || !config.secret_key || !config.paseto) reject();
	return config;
}

} // namespace

KeyMode key_mode(const core::EnvSource& env) {
	const auto mode = env("CERNERE_KEY_MODE");
	if (!mode && !env("CERNERE_KEY_DIR")) return KeyMode::legacy;
	for (const auto* name : {"DATABASE_URL", "REDIS_URL"}) if (env(name).value_or("").empty()) reject();
	if (mode == "vault" && !env("CERNERE_KEY_DIR")) return KeyMode::vault;
	if (mode == "local" && env("CERNERE_KEY_DIR")) return KeyMode::local;
	reject();
}

Config startup_config(const core::EnvSource& env) {
	const auto mode = key_mode(env);
	if (mode == KeyMode::legacy) return load_config(env);
	try {
		if (mode == KeyMode::vault) {
			auto config = load_config(env);
			if (!config.secret_key || !config.paseto || config.paseto->kid.empty()) reject();
			return config;
		}
		const Fd dir(directory(env));
		validate(dir.fd, true);
		return local_config(env, read_seed(dir.fd));
	} catch (...) { reject(); }
}

void check_key_references(const Config& config, io::Database& db) {
	// Never select a credential, digest or user identifier. A missing ID will not match any live record.
	if (!db.query("SELECT 1 FROM device_credentials WHERE revoked_at IS NULL AND expires_at > now() "
	              "AND token_key_id IS DISTINCT FROM $1 LIMIT 1",
	              {config.device_keys ? io::PgValue(config.device_keys->id) : std::nullopt}).empty()) reject();
	if (!db.query("SELECT 1 FROM user_recovery_codes WHERE revoked_at IS NULL AND used_at IS NULL "
	              "AND key_id IS DISTINCT FROM $1 LIMIT 1",
	              {config.recovery_key ? io::PgValue(config.recovery_key->id) : std::nullopt}).empty()) reject();
}

void migrate_with_local_keys(const core::EnvSource& env, io::Database& coordinator, const std::function<void()>& migrate) {
	if (key_mode(env) != KeyMode::local) reject();
	try {
		const Fd dir(directory(env));
		validate(dir.fd, true);
		if (::flock(dir.fd, LOCK_EX) != 0) reject();
		coordinator.transaction([&](io::Database& tx) {
			// The file lock serializes a shared directory. The DB lock also covers different hosts/volumes.
			tx.query("SELECT pg_advisory_xact_lock(hashtext('cernere:initial-keys:v1'))");
			struct stat st{};
			const bool fresh = ::fstatat(dir.fd, filename, &st, AT_SYMLINK_NOFOLLOW) != 0;
			if (fresh) {
				if (errno != ENOENT || !tx.query("SELECT 1 FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n ON c.relnamespace=n.oid "
				                                 "WHERE n.nspname NOT IN ('pg_catalog','information_schema') AND n.nspname NOT LIKE 'pg_toast%' "
				                                 "AND c.relkind IN ('r','p','f','m') LIMIT 1").empty()) reject();
			}
			const auto seed = fresh ? random_bytes(seed_size) : read_seed(dir.fd);
			const auto config = local_config(env, seed);
			if (!fresh && !OidcKeys::load(tx, config, true).enabled()) reject();
			// Existing migration runner uses a separate connection. Do not run DDL on a mismatched database.
			migrate();
			if (fresh) {
				if (!OidcKeys::load(tx, config).enabled()) reject();
				publish(dir.fd, seed);
			}
		});
	} catch (...) { reject(); }
}

} // namespace cr::app
