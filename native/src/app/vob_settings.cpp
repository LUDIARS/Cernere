// Domain: vob-registration
// @implements SPEC-VOB-DISCORD-REGISTRATION
// Discord Bot の設定 (discord_bot_settings の 1 行) と、それを扱う管理画面の module "discord_bot"。

#include <cctype>
#include <set>

#include "app/chain_service.hpp"
#include "app/command_util.hpp"
#include "app/dispatch.hpp"
#include "app/vob.hpp"
#include "core/integer.hpp"
#include "core/jwt.hpp"
#include "core/log.hpp"
#include "core/steps.hpp"
#include "lapilli/crypto.hpp"
#include "lapilli/text.hpp"

namespace cr::app::vob {

bool is_snowflake(std::string_view text) {
	return text.size() >= 5 && text.size() <= 25 && text.find_first_not_of("0123456789") == std::string_view::npos;
}

namespace {

constexpr int max_window_days = 90;

bool is_public_key(const std::string& text) { return text.size() == 64 && lapilli::crypto::from_hex(text).has_value(); }

/** 版を問わない UUID の形 (設定の検査は Node 版でも版を見ない)。 */
bool is_uuid(const std::string& text) {
	if (text.size() != 36) return false;
	for (std::size_t i = 0; i < text.size(); ++i) {
		const bool dash = i == 8 || i == 13 || i == 18 || i == 23;
		if (dash ? text[i] != '-' : !std::isxdigit(static_cast<unsigned char>(text[i]))) return false;
	}
	return true;
}

std::string trimmed(const MaybeText& value) { return lapilli::text::js_trim(value.value_or("")); }

// ── 入力の検査 (文言は zod と同じ。最初の 1 件だけを返す) ──

[[noreturn]] void bad(const std::string& message) { throw AppError(400, message); }

std::string type_name(const Json* value) {
	if (value == nullptr) return "undefined";
	if (value->is_null()) return "null";
	if (value->is_boolean()) return "boolean";
	if (value->is_number()) return "number";
	if (value->is_string()) return "string";
	return value->is_array() ? "array" : "object";
}

std::string text_input(const Json* value, std::size_t max) {
	if (value == nullptr || !value->is_string()) bad("Invalid input: expected string, received " + type_name(value));
	auto text = lapilli::text::js_trim(value->get_ref<const std::string&>());
	if (lapilli::text::js_length(text) > max) bad("Too big: expected string to have <=" + std::to_string(max) + " characters");
	return text;
}

/** 空は「未設定」。値があれば形を確かめる。 */
template <class Check>
MaybeText optional_input(const Json* value, const char* label, Check matches) {
	if (value != nullptr && value->is_null()) return std::nullopt;
	auto text = text_input(value, 128);
	if (text.empty()) return std::nullopt;
	if (!matches(text)) bad(std::string(label) + " の形式が正しくありません");
	return text;
}

int days_input(const Json* value) {
	if (value == nullptr || !value->is_number()) bad("Invalid input: expected number, received " + type_name(value));
	const double days = lapilli::json::js_number_value(*value);
	if (!core::jwt::is_js_integer(*value)) bad("Invalid input: expected int, received number");
	if (days > 9007199254740991.0) bad("Too big: expected int to be <=9007199254740991");
	if (days < -9007199254740991.0) bad("Too small: expected int to be >=-9007199254740991");
	if (days < 0) bad("Too small: expected number to be >=0");
	if (days > max_window_days) bad("Too big: expected number to be <=" + std::to_string(max_window_days));
	return static_cast<int>(days);
}

/** 書き込む値。bot_token が nullopt なら今のトークンを残す。 */
Settings update_input(const Json& payload) {
	static const Json empty = Json::object();
	const Json& p = payload.is_null() ? empty : payload;
	if (!p.is_object()) bad("Invalid input: expected object, received " + type_name(&p));
	Settings next;
	const auto* enabled = cmd::field(p, "enabled");
	if (enabled == nullptr || !enabled->is_boolean()) bad("Invalid input: expected boolean, received " + type_name(enabled));
	next.enabled = enabled->get<bool>();
	next.application_id = optional_input(cmd::field(p, "applicationId"), "Application ID", is_snowflake);
	next.public_key_hex = optional_input(cmd::field(p, "publicKeyHex"), "Public Key", is_public_key);
	if (const auto* token = cmd::field(p, "botToken")) {
		if (auto text = text_input(token, 256); !text.empty()) next.bot_token = std::move(text);
	}
	next.guild_id = optional_input(cmd::field(p, "guildId"), "サーバー ID", is_snowflake);
	next.organization_id = optional_input(cmd::field(p, "organizationId"), "組織 ID", is_uuid);
	next.admin_channel_id = optional_input(cmd::field(p, "adminChannelId"), "管理者チャンネル ID", is_snowflake);
	next.approval_window_days = days_input(cmd::field(p, "approvalWindowDays"));
	static const std::set<std::string> known = {"enabled",        "applicationId",  "publicKeyHex",      "botToken", "guildId",
	                                            "organizationId", "adminChannelId", "approvalWindowDays"};
	std::string extra;
	int count = 0;
	for (const auto& [key, value] : p.items()) {
		if (known.contains(key)) continue;
		extra += (count++ == 0 ? "\"" : ", \"") + key + "\"";
	}
	if (count > 0) bad((count == 1 ? "Unrecognized key: " : "Unrecognized keys: ") + extra);
	return next;
}

Json view(const Settings& s, const Config& config) {
	auto url = config.public_url;
	while (url.ends_with('/')) url.pop_back();
	return Json{{"enabled", s.enabled},
	            {"applicationId", cmd::nullable(s.application_id)},
	            {"publicKeyHex", cmd::nullable(s.public_key_hex)},
	            {"hasBotToken", s.has_bot_token},
	            {"botTokenUnreadable", s.bot_token_unreadable},
	            {"guildId", cmd::nullable(s.guild_id)},
	            {"organizationId", cmd::nullable(s.organization_id)},
	            {"adminChannelId", cmd::nullable(s.admin_channel_id)},
	            {"approvalWindowDays", *s.approval_window_days},
	            {"ready", parse_config(s, config.frontend_url).has_value()},
	            {"interactionsEndpointUrl", url + "/api/discord/vob/interactions"},
	            {"updatedAt", cmd::nullable(s.updated_at)}};
}

Json update(CommandContext& ctx, const Json& payload) {
	const auto next = update_input(payload);
	if (next.enabled) {
		// 有効にするなら、トークン (新しく入れた値か今の値) を含めて揃っていること。
		auto merged = next;
		if (!merged.bot_token) merged.bot_token = load_settings(ctx.db, ctx.config).bot_token;
		if (!parse_config(merged, "http://unused")) bad("有効にするには Application ID・Public Key・Bot トークン・サーバー ID・組織 ID が必要です");
	}
	io::PgValue encrypted;
	if (next.bot_token) {
		if (!ctx.config.secret_key) throw std::runtime_error("CERNERE_SECRET_KEY is not set");
		encrypted = core::secret_box::encrypt(*ctx.config.secret_key, *next.bot_token);
	}
	ctx.db.query("INSERT INTO discord_bot_settings (id, enabled, application_id, public_key_hex, bot_token_enc, guild_id, organization_id, admin_channel_id, "
	             "approval_window_days, updated_by_user_id, updated_at) VALUES (1, $1::boolean, $2, $3, $4, $5, $6, $7, $8::integer, $9, now()) "
	             "ON CONFLICT (id) DO UPDATE SET enabled = EXCLUDED.enabled, application_id = EXCLUDED.application_id, public_key_hex = EXCLUDED.public_key_hex, "
	             "bot_token_enc = coalesce(EXCLUDED.bot_token_enc, discord_bot_settings.bot_token_enc), guild_id = EXCLUDED.guild_id, "
	             "organization_id = EXCLUDED.organization_id, admin_channel_id = EXCLUDED.admin_channel_id, approval_window_days = EXCLUDED.approval_window_days, "
	             "updated_by_user_id = EXCLUDED.updated_by_user_id, updated_at = EXCLUDED.updated_at",
	             {std::string(next.enabled ? "true" : "false"), next.application_id, next.public_key_hex, encrypted, next.guild_id, next.organization_id,
	              next.admin_channel_id, std::to_string(*next.approval_window_days), ctx.user_id});
	return view(load_settings(ctx.db, ctx.config), ctx.config);
}

/** Discord に /register (/登録) を登録し、登録された名前を返す (上書きなので何度でも同じ結果)。 */
Json put_slash_commands(const Settings& stored, const Outbound& fetch) {
	OutboundRequest request;
	request.method = "PUT";
	request.url = "https://discord.com/api/v10/applications/" + stored.application_id.value_or("") + "/guilds/" + stored.guild_id.value_or("") + "/commands";
	request.headers = {{"Authorization", "Bot " + stored.bot_token.value_or("")}, {"Content-Type", "application/json"}};
	request.body = lapilli::json::stringify(Json::array({Json{{"name", "register"},
	                                                          {"name_localizations", Json{{"ja", "登録"}}},
	                                                          {"description", "Get a one-time Cernere registration link"},
	                                                          {"description_localizations", Json{{"ja", "Cernere の登録リンクを受け取る (本人だけに表示、30 分・1 回限り)"}}},
	                                                          {"type", 1},
	                                                          {"dm_permission", false}}}));
	const auto res = fetch(request);
	if (!res.ok()) {
		throw AppError(502, "Discord command registration failed (" + std::to_string(res.status) + ")", "discord_command_registration_failed");
	}
	Json names = Json::array();
	const auto saved = res.json().value_or(Json::array());
	if (saved.is_array()) {
		for (const auto& command : saved) {
			const auto* name = cmd::field(command, "name");
			if (name != nullptr && name->is_string() && !name->get_ref<const std::string&>().empty()) names.push_back(*name);
		}
	}
	return Json{{"registered", std::move(names)}};
}

/** 保存済みの設定で、コマンドを登録する。 */
Json register_slash_commands(io::Database& db, const Config& config, const Outbound& fetch, core::Steps& steps) {
	core::StepSequence stages(steps, steps.root(), {"settings", "put"});
	stages.next();
	Settings stored;
	try {
		stored = load_settings(db, config);
	} catch (const std::exception&) {
		stages.fail({"database-failed", true});
		throw;
	}
	if (!is_snowflake(stored.application_id.value_or("")) || !is_snowflake(stored.guild_id.value_or("")) || stored.bot_token.value_or("").empty()) {
		stages.fail({"not-configured"});
		bad("先に Application ID・Bot トークン・サーバー ID を保存してください");
	}
	stages.next();
	try {
		auto registered = put_slash_commands(stored, fetch);
		stages.finish(registered, core::StepEffect::committed);
		return registered;
	} catch (const AppError&) {
		stages.fail({"refused", true});
		throw;
	} catch (const std::exception&) {
		stages.fail({"unreachable", true, core::StepEffect::unknown});
		throw;
	}
}

// 台帳の番号。記録に残るので、使い回さない。
constexpr std::uint16_t register_commands_operation = 0x1201;
constexpr std::int64_t register_commands_timeout_ms = 45'000, register_commands_retain_ms = 600'000;

} // namespace

std::optional<VobConfig> parse_config(const Settings& s, const std::string& frontend_url) {
	if (!s.enabled) return std::nullopt;
	VobConfig out{.application_id = trimmed(s.application_id),
	              .public_key_hex = trimmed(s.public_key_hex),
	              .bot_token = trimmed(s.bot_token),
	              .guild_id = trimmed(s.guild_id),
	              .organization_id = trimmed(s.organization_id),
	              .admin_channel_id = {},
	              .approval_window_days = 0,
	              .frontend_url = {}};
	const auto channel = trimmed(s.admin_channel_id);
	if (!is_snowflake(out.application_id) || !is_public_key(out.public_key_hex) || out.bot_token.empty()) return std::nullopt;
	if (!is_snowflake(out.guild_id) || !is_uuid(out.organization_id)) return std::nullopt;
	if (!channel.empty() && !is_snowflake(channel)) return std::nullopt;
	if (!s.approval_window_days || *s.approval_window_days < 0 || *s.approval_window_days > max_window_days) return std::nullopt;
	if (!channel.empty()) out.admin_channel_id = channel;
	out.approval_window_days = *s.approval_window_days;
	out.frontend_url = lapilli::text::js_trim(frontend_url);
	while (out.frontend_url.ends_with('/')) out.frontend_url.pop_back();
	return out;
}

Settings load_settings(io::Database& db, const Config& config) {
	const auto rows = db.query("SELECT enabled, application_id, public_key_hex, bot_token_enc, guild_id, organization_id, admin_channel_id, approval_window_days::text, " +
	                           cmd::iso("updated_at") + " FROM discord_bot_settings WHERE id = 1");
	Settings s;
	if (rows.empty()) return s;
	const auto& row = rows.rows[0];
	s.enabled = row[0] == "t";
	s.application_id = row[1];
	s.public_key_hex = row[2];
	s.has_bot_token = !row[3].value_or("").empty();
	if (s.has_bot_token) {
		try {
			if (!config.secret_key && core::secret_box::is_encrypted(*row[3])) throw std::runtime_error("CERNERE_SECRET_KEY is not set");
			s.bot_token = config.secret_key ? core::secret_box::decrypt(*config.secret_key, *row[3]) : *row[3];
		} catch (const std::exception&) {
			// 鍵が違う・壊れている。平文とはみなさず、機能を止める。
			core::log::error("[vob] stored Discord bot token could not be decrypted");
			s.bot_token_unreadable = true;
		}
	}
	s.guild_id = row[4];
	s.organization_id = row[5];
	s.admin_channel_id = row[6];
	s.approval_window_days = core::require_integer<int>(*row[7]);
	s.updated_at = row[8];
	return s;
}

std::optional<VobConfig> load_config(io::Database& db, const Config& config) { return parse_config(load_settings(db, config), config.frontend_url); }

void register_commands(Dispatcher& d, External& external) {
	d.declare_module("discord_bot", "Unknown discord_bot action", false);
	const auto admin = [&d](const std::string& action, CommandHandler handler) {
		d.add("discord_bot", action, [action, handler = std::move(handler)](CommandContext& ctx, const Json& p) {
			if (!is_effective_admin(ctx.db, ctx.user_id)) throw AppError(403, "System admin required");
			try {
				return handler(ctx, p);
			} catch (const AppError&) {
				throw;
			} catch (const std::exception& error) {
				const char* kind = dynamic_cast<const io::DbError*>(&error) != nullptr ? "database" : "internal";
				core::log::error("[vob] discord_bot." + action + " failed: " + kind);
				throw AppError(503, "Discord Bot の設定を読み書きできませんでした。");
			}
		});
	};
	admin("get", [](CommandContext& ctx, const Json&) { return view(load_settings(ctx.db, ctx.config), ctx.config); });
	admin("update", update);
	admin("register_commands", [&external](CommandContext& ctx, const Json&) { return register_slash_commands(ctx.db, ctx.config, external.fetch, core::silent_steps()); });
}

void register_chains(chain::Service& chains, External& external) {
	chain::Definition out;
	out.operation.operation = register_commands_operation;
	out.operation.root_name = "discord-bot-register-commands";
	out.operation.timeout_ms = register_commands_timeout_ms;
	out.operation.retain_ms = register_commands_retain_ms;
	out.operation.durable = true;
	out.operation.required_units = 3;
	out.operation.required_depth = 2;
	out.path = "/api/discord-bot/register-commands";
	out.module = "discord_bot";
	out.action = "register_commands";
	out.prepare = [&external](CommandContext& ctx, const Json& fields) {
		if (!is_effective_admin(ctx.db, ctx.user_id)) throw AppError(403, "System admin required");
		if (!fields.empty()) bad("register-commands takes no fields");
		return chain::Job{[&db = ctx.db, &config = ctx.config, &external](core::Steps& steps) { return register_slash_commands(db, config, external.fetch, steps); },
		                  "discord-bot-register-commands"};
	};
	chains.add(std::move(out));
}

} // namespace cr::app::vob
