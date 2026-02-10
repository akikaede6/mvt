#pragma once

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <string>

namespace mwt::http {

inline void set_json(httplib::Response &res, int status, const nlohmann::json &body) {
  res.status = status;
  res.set_content(body.dump(), "application/json; charset=utf-8");
}

inline void set_error(httplib::Response &res, int status, const std::string &code,
                      const std::string &message) {
  nlohmann::json body = {{"error", {{"code", code}, {"message", message}}}};
  set_json(res, status, body);
}

inline nlohmann::json parse_json_body(const httplib::Request &req, httplib::Response &res) {
  auto j = nlohmann::json::parse(req.body, nullptr, false);
  if (j.is_discarded()) {
    set_error(res, 400, "bad_request", "Invalid JSON body");
  }
  return j;
}

inline int parse_int_param(const httplib::Request &req, const std::string &key, int def,
                           int minv, int maxv) {
  if (!req.has_param(key)) return def;
  try {
    int v = std::stoi(req.get_param_value(key));
    if (v < minv) return minv;
    if (v > maxv) return maxv;
    return v;
  } catch (...) {
    return def;
  }
}

}  // namespace mwt::http

