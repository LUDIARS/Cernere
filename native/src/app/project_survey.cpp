// Domain: project-data
// @spec Volputas アンケート回答保管
#include "app/command_util.hpp"
#include "app/input_uuid.hpp"
#include "app/project_dispatch.hpp"
#include "core/integer.hpp"
#include "core/time.hpp"
#include "lapilli/text.hpp"
#include <regex>

namespace cr::app {
namespace {
void check(bool valid) {
	if (!valid)
		throw AppError(400, "Invalid survey request");
}
std::string uuid(const Json &id) {
	check(id.is_string());
	auto value = id.get<std::string>();
	check(is_input_uuid(value));
	return value;
}
std::string user(const ProjectCommandContext &ctx, const Json &p, std::size_t count) {
	if (ctx.project_key != "voluptas")
		throw AppError(403, "Voluptas survey commands require the Voluptas project");
	check(p.size() == count && p.contains("userId"));
	return uuid(p.at("userId"));
}
Json statuses(ProjectCommandContext &ctx, const Json &p) {
	auto id = user(ctx, p, 2);
	check(p.contains("surveyIds") && p.at("surveyIds").is_array() && p.at("surveyIds").size() <= 500);
	auto &requested = p.at("surveyIds");
	for (auto &item : requested)
		uuid(item);
	Json ids = Json::array();
	if (!requested.empty()) {
		auto rows = ctx.db.query("SELECT survey_id FROM volputas_survey_responses WHERE user_id=$1 AND survey_id IN "
		                         "(SELECT value::uuid FROM jsonb_array_elements_text($2::jsonb))",
		                         {id, requested.dump()});
		for (auto &row : rows.rows)
			ids.push_back(*row[0]);
	}
	return Json{{"answeredSurveyIds", ids}};
}
Json response(ProjectCommandContext &ctx, const Json &p) {
	auto id = user(ctx, p, 2);
	check(p.contains("surveyId"));
	auto rows = ctx.db.query("SELECT r.survey_id," + cmd::iso("r.submitted_at") +
	                             ",a.question_id,a.answer_text,a.answer_int FROM volputas_survey_responses r LEFT JOIN "
	                             "volputas_survey_answers a ON a.response_id=r.id WHERE r.user_id=$1 AND "
	                             "r.survey_id=$2 ORDER BY a.question_id",
	                         {id, uuid(p.at("surveyId"))});
	if (rows.empty())
		return nullptr;
	Json answers = Json::array();
	for (auto &row : rows.rows) {
		if (!row[2])
			continue;
		check(row[3].has_value() != row[4].has_value());
		Json answer{{"questionId", *row[2]}};
		if (row[3])
			answer["textValue"] = *row[3];
		else
			answer["intValue"] = core::require_integer<int>(*row[4]);
		answers.push_back(answer);
	}
	return Json{{"surveyId", *rows.rows.front()[0]}, {"submittedAt", *rows.rows.front()[1]}, {"answers", answers}};
}
Json save(ProjectCommandContext &ctx, const Json &p) {
	auto id = user(ctx, p, 3);
	check(p.contains("surveyId") && p.contains("answers"));
	auto survey = uuid(p.at("surveyId"));
	auto &answers = p.at("answers");
	check(answers.is_array() && answers.size() <= 100);
	std::set<std::string> seen;
	static const std::regex valid("[a-z][a-z0-9_-]{0,99}");
	for (auto &a : answers) {
		check(a.size() == 2 && a.contains("questionId") && a.at("questionId").is_string());
		auto q = a.at("questionId").get<std::string>();
		check(q.size() <= 100 && std::regex_match(q, valid) && seen.insert(q).second);
		if (a.contains("textValue")) {
			check(a.at("textValue").is_string());
			auto &text = a.at("textValue").get_ref<const std::string &>();
			check(text.find('\0') == std::string::npos && lapilli::text::to_utf16(text).size() <= 4000);
		} else {
			check(a.contains("intValue") && a.at("intValue").is_number_integer() && a.at("intValue") >= INT32_MIN &&
			      a.at("intValue") <= INT32_MAX);
		}
	}
	auto now = core::to_iso8601(core::now_ms());
	ctx.db.transaction([&](io::Database &tx) {
		auto rows = tx.query("INSERT INTO volputas_survey_responses(survey_id,user_id,submitted_at,updated_at) "
		                     "VALUES($1,$2,$3,$3) ON CONFLICT(survey_id,user_id) DO UPDATE SET "
		                     "submitted_at=excluded.submitted_at,updated_at=excluded.updated_at RETURNING id",
		                     {survey, id, now});
		auto response_id = rows.at(0, "id");
		tx.query("DELETE FROM volputas_survey_answers WHERE response_id=$1", {response_id});
		if (!answers.empty())
			tx.query(
			    "INSERT INTO volputas_survey_answers(response_id,question_id,answer_text,answer_int) SELECT "
			    "$1,v->>'questionId',v->>'textValue',(v->>'intValue')::integer FROM jsonb_array_elements($2::jsonb) v",
			    {response_id, answers.dump()});
	});
	return Json{{"surveyId", survey}, {"answers", answers}, {"submittedAt", now}};
}
} // namespace
void register_survey(ProjectDispatcher &d) {
	d.add("voluptas_survey", "list_response_statuses", statuses);
	d.add("voluptas_survey", "get_response", response);
	d.add("voluptas_survey", "save_response", save);
}
} // namespace cr::app
