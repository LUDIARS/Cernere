// Domain: signup-fields
// @spec サービス経由ログイン時の「そのサービスで使うデータ」入力 設計 / 3. 判定 (Cernere 側)
#pragma once
#include "app/consent.hpp"
#include "app/dispatch.hpp"

namespace cr::app::signup {
struct Form {
	std::string project;
	std::map<std::string, std::string> tables;
	Json version = nullptr, seen = Json::array(), all = Json::array(), asked = Json::array(), missing = Json::array(),
	     optional = Json::array();
	Json describe(bool review) const;
};
// Pure policy functions, also used by the Node golden tests.
Json declaration(const Json &raw);
void check_submission(io::Database &, const std::string &, Json &, const Json &);
void evaluate(Form &, const Json &values, const Json &seen_version);
Json validate(const Json &fields, const Json &input);
std::optional<std::string> return_origin(const std::string &return_to);
Form load(io::Database &, const std::string &user, const std::string &project, const std::string &slug,
          const Json &definition, const Json &grants = nullptr, const Json &denials = nullptr);
void write(io::Database &, io::Redis &, const std::string &user, const Form &, const Json &values, bool save_seen);
void register_commands(Dispatcher &);
} // namespace cr::app::signup
