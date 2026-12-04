#pragma once
#include "boost/json.hpp"
#include <expected>
#include <string>

namespace watch::weather {
using Document = std::expected<boost::json::value, std::string>;
struct Place { std::string id, name, area, path; };
std::string host_name(std::string host);
bool is_legacy_host(std::string_view host);
std::string query_value(std::string_view value);
std::string status_error(int status);
Document decode(std::string_view bytes);
std::expected<Place, std::string> place(const boost::json::value &doc);
std::expected<boost::json::object, std::string> observation(const boost::json::value &doc, const Place &place);
std::expected<boost::json::object, std::string> observation_v7(const boost::json::value &doc, const Place &place);
void merge_daily_v7(const boost::json::value &doc, boost::json::object &out);
void merge_daily_v1(const boost::json::value &doc, boost::json::object &out);
void merge_hourly_v7(const boost::json::value &doc, boost::json::object &out);
void merge_hourly_v1(const boost::json::value &doc, boost::json::object &out);
}
