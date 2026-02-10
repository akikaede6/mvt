#include <httplib.h>
#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <cctype>
#include <cmath>

#include <sqlite3.h>

#include "app/config.h"
#include "app/records.h"
#include "db/database.h"
#include "db/migrations.h"
#include "http/http_common.h"
#include "util/crypto.h"
#include "util/csv.h"
#include "util/html_table.h"
#include "util/time.h"
#include "util/uuid.h"
#include "util/zip.h"
#include "util/zip_reader.h"
#include "util/wps.h"
#include "util/xlsx.h"

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

struct FieldDef {
  std::string id;
  std::string table_id;
  std::string name;
  std::string type;
  bool is_required = false;
  json options = json::object();
};

struct User {
  std::string id;
  std::string username;
  std::string display_name;
  bool is_admin = false;
};

struct ImportCancelRegistry {
  struct Entry {
    std::shared_ptr<std::atomic<bool>> cancelled;
  };

  std::mutex mtx;
  std::unordered_map<std::string, Entry> by_token;

  void register_token(const std::string &token, std::shared_ptr<std::atomic<bool>> cancelled) {
    if (token.empty()) return;
    std::lock_guard<std::mutex> lock(mtx);
    by_token[token] = Entry{std::move(cancelled)};
  }

  void unregister_token(const std::string &token) {
    if (token.empty()) return;
    std::lock_guard<std::mutex> lock(mtx);
    by_token.erase(token);
  }

  bool cancel(const std::string &token) {
    if (token.empty()) return false;
    std::lock_guard<std::mutex> lock(mtx);
    auto it = by_token.find(token);
    if (it == by_token.end()) return false;
    if (it->second.cancelled) it->second.cancelled->store(true);
    return true;
  }
};

json user_to_json(const User &u) {
  return {{"id", u.id}, {"username", u.username}, {"display_name", u.display_name}, {"is_admin", u.is_admin}};
}

std::string csv_escape(std::string_view s) {
  bool need_quotes = false;
  for (char c : s) {
    if (c == '"' || c == ',' || c == '\n' || c == '\r') {
      need_quotes = true;
      break;
    }
  }
  if (!need_quotes) return std::string(s);
  std::string out;
  out.reserve(s.size() + 2);
  out.push_back('"');
  for (char c : s) {
    if (c == '"') out.push_back('"');
    out.push_back(c);
  }
  out.push_back('"');
  return out;
}

std::string html_escape(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (char c : s) {
    switch (c) {
      case '&': out.append("&amp;"); break;
      case '<': out.append("&lt;"); break;
      case '>': out.append("&gt;"); break;
      case '"': out.append("&quot;"); break;
      case '\'': out.append("&#039;"); break;
      default: out.push_back(c); break;
    }
  }
  return out;
}

std::string trim_copy(std::string_view s) {
  std::size_t a = 0;
  while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
  std::size_t b = s.size();
  while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
  return std::string(s.substr(a, b - a));
}

std::vector<std::string> split_list(std::string_view s) {
  // Prefer ';' (export format), fallback to ',' for convenience.
  std::vector<std::string> out;
  auto split_by = [&](char delim) {
    out.clear();
    std::size_t start = 0;
    while (start <= s.size()) {
      std::size_t pos = s.find(delim, start);
      if (pos == std::string_view::npos) pos = s.size();
      std::string part = trim_copy(s.substr(start, pos - start));
      if (!part.empty()) out.push_back(std::move(part));
      if (pos == s.size()) break;
      start = pos + 1;
    }
  };

  split_by(';');
  if (out.size() <= 1 && s.find(',') != std::string_view::npos) split_by(',');
  return out;
}

bool is_leap_year(int y) {
  if ((y % 4) != 0) return false;
  if ((y % 100) != 0) return true;
  return (y % 400) == 0;
}

int days_in_month(int y, int m) {
  static const int kDays[] = {0, 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  if (m < 1 || m > 12) return 0;
  if (m == 2) return kDays[m] + (is_leap_year(y) ? 1 : 0);
  return kDays[m];
}

bool parse_iso_date_ymd(std::string_view s, int &y, int &m, int &d) {
  // yyyy-mm-dd only.
  if (s.size() != 10) return false;
  if (s[4] != '-' || s[7] != '-') return false;
  auto is_d = [](char c) { return c >= '0' && c <= '9'; };
  for (int i = 0; i < 10; ++i) {
    if (i == 4 || i == 7) continue;
    if (!is_d(s[i])) return false;
  }
  y = std::stoi(std::string(s.substr(0, 4)));
  m = std::stoi(std::string(s.substr(5, 2)));
  d = std::stoi(std::string(s.substr(8, 2)));
  if (m < 1 || m > 12) return false;
  const int dim = days_in_month(y, m);
  if (d < 1 || d > dim) return false;
  return true;
}

std::string format_ymd(int y, int m, int d) {
  auto pad2 = [](int v) {
    std::string s = std::to_string(v);
    if (s.size() == 1) s.insert(s.begin(), '0');
    return s;
  };
  std::string out;
  out.reserve(10);
  std::string ys = std::to_string(y);
  if (ys.size() < 4) ys.insert(ys.begin(), 4 - ys.size(), '0');
  out.append(ys.substr(0, 4));
  out.push_back('-');
  out.append(pad2(m));
  out.push_back('-');
  out.append(pad2(d));
  return out;
}

// Howard Hinnant's date algorithms, adapted (no <chrono> calendar types dependency).
// Returns days since 1970-01-01.
int days_from_civil(int y, unsigned m, unsigned d) {
  y -= m <= 2;
  const int era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = static_cast<unsigned>(y - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + static_cast<int>(doe) - 719468;
}

void civil_from_days(int z, int &y, unsigned &m, unsigned &d) {
  z += 719468;
  const int era = (z >= 0 ? z : z - 146096) / 146097;
  const unsigned doe = static_cast<unsigned>(z - era * 146097);
  const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  y = static_cast<int>(yoe) + era * 400;
  const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const unsigned mp = (5 * doy + 2) / 153;
  d = doy - (153 * mp + 2) / 5 + 1;
  m = mp + (mp < 10 ? 3 : -9);
  y += (m <= 2);
}

std::optional<std::string> normalize_date_cell(std::string_view s) {
  const std::string t0 = trim_copy(s);
  if (t0.empty()) return std::nullopt;

  std::string t = t0;
  // Strip time component if present.
  const auto cut = t.find_first_of("T ");
  if (cut != std::string::npos && cut >= 8) {
    t = t.substr(0, cut);
  }

  // Common separator normalization.
  for (auto &c : t) {
    if (c == '/' || c == '.') c = '-';
  }

  // Prefer ISO yyyy-mm-dd first 10 chars if present.
  if (t.size() >= 10) {
    std::string_view ten(t.data(), 10);
    // Accept yyyy/mm/dd or yyyy.mm.dd by mapping to yyyy-mm-dd.
    std::string iso(ten);
    if (iso.size() == 10) {
      if ((iso[4] == '/' || iso[4] == '.') && (iso[7] == '/' || iso[7] == '.')) {
        iso[4] = '-';
        iso[7] = '-';
      }
      int y = 0, m = 0, d = 0;
      if (parse_iso_date_ymd(iso, y, m, d)) return iso;
    }
  }

  // Extract numeric parts.
  std::vector<long long> parts;
  parts.reserve(6);
  for (std::size_t i = 0; i < t.size();) {
    if (!std::isdigit(static_cast<unsigned char>(t[i]))) {
      ++i;
      continue;
    }
    std::size_t j = i;
    while (j < t.size() && std::isdigit(static_cast<unsigned char>(t[j]))) ++j;
    try {
      parts.push_back(std::stoll(t.substr(i, j - i)));
    } catch (...) {
      return std::nullopt;
    }
    i = j;
    if (parts.size() >= 6) break;
  }

  if (parts.size() >= 3) {
    const int y = static_cast<int>(parts[0]);
    const int m = static_cast<int>(parts[1]);
    const int d = static_cast<int>(parts[2]);
    if (m < 1 || m > 12) return std::nullopt;
    const int dim = days_in_month(y, m);
    if (d < 1 || d > dim) return std::nullopt;
    return format_ymd(y, m, d);
  }

  // yyyyMMdd
  if (t.size() == 8) {
    bool all_digits = true;
    for (char c : t) {
      if (!std::isdigit(static_cast<unsigned char>(c))) {
        all_digits = false;
        break;
      }
    }
    if (all_digits) {
      const int y = std::stoi(t.substr(0, 4));
      const int m = std::stoi(t.substr(4, 2));
      const int d = std::stoi(t.substr(6, 2));
      if (m < 1 || m > 12) return std::nullopt;
      const int dim = days_in_month(y, m);
      if (d < 1 || d > dim) return std::nullopt;
      return format_ymd(y, m, d);
    }
  }

  // Excel serial date (most xlsx dates are numeric). We treat modern serials (>= 60) as:
  // date = 1899-12-30 + serial days. This matches Excel's 1900 date system for serial>=60.
  try {
    std::size_t used = 0;
    const double x = std::stod(t0, &used);
    if (used == t0.size() && std::isfinite(x)) {
      const long long serial_ll = static_cast<long long>(std::floor(x));
      if (serial_ll >= 60 && serial_ll <= 200000) {
        const int base = days_from_civil(1899, 12, 30);
        const int z = base + static_cast<int>(serial_ll);
        int y = 0;
        unsigned m = 0, d = 0;
        civil_from_days(z, y, m, d);
        return format_ymd(y, static_cast<int>(m), static_cast<int>(d));
      }
    }
  } catch (...) {
  }

  return std::nullopt;
}

bool is_allowed_field_type(const std::string &t) {
  static const std::unordered_map<std::string, bool> k = {
      {"string", true},      {"int", true},       {"float", true},
      {"enum_single", true}, {"enum_multi", true},{"image", true},
      {"date", true},
      {"link", true},
  };
  return k.find(t) != k.end();
}

std::string json_type_name(const json &v) {
  if (v.is_null()) return "null";
  if (v.is_boolean()) return "boolean";
  if (v.is_number_integer()) return "int";
  if (v.is_number_float()) return "float";
  if (v.is_number()) return "number";
  if (v.is_string()) return "string";
  if (v.is_array()) return "array";
  if (v.is_object()) return "object";
  return "unknown";
}

bool validate_enum_choice(const json &choices, const std::string &val) {
  if (!choices.is_array()) return false;
  for (const auto &c : choices) {
    if (c.is_string() && c.get<std::string>() == val) return true;
  }
  return false;
}

std::optional<std::string> validate_value(const FieldDef &field, const json &value) {
  const auto &t = field.type;
  if (value.is_null()) return std::nullopt;  // null means clear, allowed here

  if (t == "string") {
    if (!value.is_string()) return "Expected string, got " + json_type_name(value);
    return std::nullopt;
  }
  if (t == "int") {
    if (!value.is_number_integer()) return "Expected int, got " + json_type_name(value);
    return std::nullopt;
  }
  if (t == "float") {
    if (!value.is_number()) return "Expected number, got " + json_type_name(value);
    return std::nullopt;
  }
  if (t == "date") {
    if (!value.is_string()) return "Expected string (yyyy-mm-dd), got " + json_type_name(value);
    const std::string s = value.get<std::string>();
    int y = 0, m = 0, d = 0;
    if (!parse_iso_date_ymd(s, y, m, d)) return "Invalid date (expected yyyy-mm-dd)";
    return std::nullopt;
  }
  if (t == "enum_single") {
    if (!value.is_string()) return "Expected string (choice), got " + json_type_name(value);
    const auto &choices = field.options.value("choices", json::array());
    const std::string v = value.get<std::string>();
    if (!validate_enum_choice(choices, v)) return "Invalid enum choice: " + v;
    return std::nullopt;
  }
  if (t == "enum_multi") {
    if (!value.is_array()) return "Expected array[string], got " + json_type_name(value);
    const auto &choices = field.options.value("choices", json::array());
    for (const auto &v : value) {
      if (!v.is_string()) return "Expected array[string], got array[" + json_type_name(v) + "]";
      const std::string s = v.get<std::string>();
      if (!validate_enum_choice(choices, s)) return "Invalid enum choice: " + s;
    }
    return std::nullopt;
  }
  if (t == "image") {
    if (value.is_string()) {
      if (value.get<std::string>().empty()) return "image_id must not be empty";
      return std::nullopt;
    }
    if (value.is_array()) {
      if (value.empty()) return "Expected non-empty array[string] (image_id list)";
      for (const auto &v : value) {
        if (!v.is_string()) return "Expected array[string], got array[" + json_type_name(v) + "]";
        if (v.get<std::string>().empty()) return "image_id must not be empty";
      }
      return std::nullopt;
    }
    return "Expected string or array[string] (image_id), got " + json_type_name(value);
  }
  if (t == "link") {
    const bool multi = field.options.value("multi", false);
    if (!multi) {
      if (!value.is_string()) return "Expected string (record_id), got " + json_type_name(value);
      return std::nullopt;
    }
    if (!value.is_array()) return "Expected array[string], got " + json_type_name(value);
    for (const auto &v : value) {
      if (!v.is_string()) return "Expected array[string], got array[" + json_type_name(v) + "]";
    }
    return std::nullopt;
  }

  return "Unknown field type";
}

std::unordered_map<std::string, FieldDef> load_fields_for_table(mwt::db::Database &db,
                                                                const std::string &table_id) {
  return db.with_connection([&](sqlite3 *conn) {
    std::unordered_map<std::string, FieldDef> out;
    mwt::db::Statement st(conn,
                          "SELECT id, table_id, name, type, is_required, options_json FROM fields "
                          "WHERE table_id = ? ORDER BY created_at ASC;");
    st.bind_text(1, table_id);
    while (st.step()) {
      FieldDef f;
      f.id = st.column_text(0);
      f.table_id = st.column_text(1);
      f.name = st.column_text(2);
      f.type = st.column_text(3);
      f.is_required = (st.column_int(4) != 0);
      auto opt = json::parse(st.column_text(5), nullptr, false);
      f.options = opt.is_discarded() ? json::object() : opt;
      out.emplace(f.id, std::move(f));
    }
    return out;
  });
}

std::optional<std::string> table_document_id(mwt::db::Database &db, const std::string &table_id) {
  return db.with_connection([&](sqlite3 *conn) -> std::optional<std::string> {
    mwt::db::Statement st(conn, "SELECT document_id FROM tables WHERE id = ? LIMIT 1;");
    st.bind_text(1, table_id);
    if (!st.step()) return std::nullopt;
    return st.column_text(0);
  });
}

bool record_exists_in_table(mwt::db::Database &db, const std::string &table_id,
                            const std::string &record_id) {
  return db.with_connection([&](sqlite3 *conn) {
    mwt::db::Statement st(conn, "SELECT 1 FROM records WHERE id = ? AND table_id = ? LIMIT 1;");
    st.bind_text(1, record_id);
    st.bind_text(2, table_id);
    return st.step();
  });
}

json field_to_json(const FieldDef &f) {
  return {
      {"id", f.id},
      {"table_id", f.table_id},
      {"name", f.name},
      {"type", f.type},
      {"is_required", f.is_required},
      {"options", f.options},
  };
}

std::optional<std::string> bearer_token(const httplib::Request &req) {
  // 1) Prefer Authorization header.
  if (req.has_header("Authorization")) {
    const std::string auth = req.get_header_value("Authorization");
    const std::string prefix = "Bearer ";
    if (auth.rfind(prefix, 0) == 0) {
      const std::string token = auth.substr(prefix.size());
      if (!token.empty()) return token;
    }
  }

  // 2) Fallback: token cookie for browser subrequests (e.g., <img>) that can't set Authorization header.
  if (!req.has_header("Cookie")) return std::nullopt;
  const std::string cookie = req.get_header_value("Cookie");

  auto trim = [](std::string_view s) -> std::string_view {
    std::size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    std::size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
  };

  auto cookie_value = [&](std::string_view name) -> std::optional<std::string> {
    std::size_t pos = 0;
    while (pos < cookie.size()) {
      std::size_t semi = cookie.find(';', pos);
      if (semi == std::string::npos) semi = cookie.size();
      std::string_view part = trim(std::string_view(cookie).substr(pos, semi - pos));
      std::size_t eq = part.find('=');
      if (eq != std::string::npos) {
        std::string_view k = trim(part.substr(0, eq));
        std::string_view v = trim(part.substr(eq + 1));
        if (k == name) return std::string(v);
      }
      pos = semi + 1;
    }
    return std::nullopt;
  };

  auto tok = cookie_value("mvt_token");
  if (!tok || tok->empty()) return std::nullopt;
  return tok;
}

bool any_users_exist(mwt::db::Database &db) {
  return db.with_connection([&](sqlite3 *conn) {
    mwt::db::Statement st(conn, "SELECT COUNT(*) FROM users;");
    if (!st.step()) return false;
    return st.column_int64(0) > 0;
  });
}

std::optional<User> user_by_session_token(mwt::db::Database &db, const std::string &token) {
  const auto now = mwt::util::unix_ms();
  return db.with_connection([&](sqlite3 *conn) -> std::optional<User> {
    mwt::db::Statement st(
        conn,
        "SELECT u.id, u.username, u.display_name, u.is_admin "
        "FROM sessions s JOIN users u ON u.id = s.user_id "
        "WHERE s.token = ? AND s.expires_at > ? LIMIT 1;");
    st.bind_text(1, token);
    st.bind_int64(2, now);
    if (!st.step()) return std::nullopt;
    User u;
    u.id = st.column_text(0);
    u.username = st.column_text(1);
    u.display_name = st.column_text(2);
    u.is_admin = st.column_int(3) != 0;
    return u;
  });
}

std::optional<User> require_user(mwt::db::Database &db, const httplib::Request &req,
                                httplib::Response &res) {
  auto tok = bearer_token(req);
  if (!tok) {
    mwt::http::set_error(res, 401, "unauthorized", "Missing Authorization: Bearer <token>");
    return std::nullopt;
  }
  auto u = user_by_session_token(db, *tok);
  if (!u) {
    mwt::http::set_error(res, 401, "unauthorized", "Invalid or expired token");
    return std::nullopt;
  }
  return u;
}

bool can_access_document(mwt::db::Database &db, const User &user, const std::string &document_id) {
  // Data isolation:
  // - Everybody (including admins) can access documents they own.
  // - Admins can additionally access legacy/orphan documents where owner_user_id is NULL/empty.
  return db.with_connection([&](sqlite3 *conn) {
    mwt::db::Statement st(conn, "SELECT owner_user_id FROM documents WHERE id = ? LIMIT 1;");
    st.bind_text(1, document_id);
    if (!st.step()) return false;
    const std::string owner = st.column_text(0);  // empty means NULL/unowned
    if (!owner.empty()) return owner == user.id;
    return user.is_admin;
  });
}

bool can_access_table(mwt::db::Database &db, const User &user, const std::string &table_id) {
  auto doc_id = table_document_id(db, table_id);
  if (!doc_id) return false;
  return can_access_document(db, user, *doc_id);
}

std::optional<std::string> record_table_id(mwt::db::Database &db, const std::string &record_id) {
  return db.with_connection([&](sqlite3 *conn) -> std::optional<std::string> {
    mwt::db::Statement st(conn, "SELECT table_id FROM records WHERE id = ? LIMIT 1;");
    st.bind_text(1, record_id);
    if (!st.step()) return std::nullopt;
    return st.column_text(0);
  });
}

std::optional<std::string> field_table_id(mwt::db::Database &db, const std::string &field_id) {
  return db.with_connection([&](sqlite3 *conn) -> std::optional<std::string> {
    mwt::db::Statement st(conn, "SELECT table_id FROM fields WHERE id = ? LIMIT 1;");
    st.bind_text(1, field_id);
    if (!st.step()) return std::nullopt;
    return st.column_text(0);
  });
}

bool can_access_record(mwt::db::Database &db, const User &user, const std::string &record_id) {
  auto tid = record_table_id(db, record_id);
  if (!tid) return false;
  return can_access_table(db, user, *tid);
}

bool can_access_field(mwt::db::Database &db, const User &user, const std::string &field_id) {
  auto tid = field_table_id(db, field_id);
  if (!tid) return false;
  return can_access_table(db, user, *tid);
}

bool can_access_image(mwt::db::Database &db, const User &user, const std::string &image_id) {
  // Same isolation rule as documents.
  return db.with_connection([&](sqlite3 *conn) {
    mwt::db::Statement st(conn, "SELECT owner_user_id FROM images WHERE id = ? LIMIT 1;");
    st.bind_text(1, image_id);
    if (!st.step()) return false;
    const std::string owner = st.column_text(0);  // empty means NULL/unowned
    if (!owner.empty()) return owner == user.id;
    return user.is_admin;
  });
}

std::string create_session_token(mwt::db::Database &db, const std::string &user_id) {
  const auto now = mwt::util::unix_ms();
  const auto session_id = mwt::util::uuid_v4();
  const auto token = mwt::util::random_hex(32);
  const int64_t expires_at = now + 7LL * 24 * 60 * 60 * 1000;  // 7 days

  db.with_connection([&](sqlite3 *conn) {
    mwt::db::Statement st(
        conn,
        "INSERT INTO sessions (id, user_id, token, created_at, expires_at) VALUES (?, ?, ?, ?, ?);");
    st.bind_text(1, session_id);
    st.bind_text(2, user_id);
    st.bind_text(3, token);
    st.bind_int64(4, now);
    st.bind_int64(5, expires_at);
    st.step();
    return 0;
  });
  return token;
}

}  // namespace

int main(int argc, char **argv) {
  try {
    auto cfg = mwt::app::parse_args(argc, argv);

    fs::create_directories(cfg.data_dir);
    fs::create_directories(fs::path(cfg.data_dir) / "images");

    mwt::db::Database db(cfg.db_path);
    mwt::db::apply_migrations(db);

    // ---------------- Operator tools (no HTTP server) ----------------
    if (cfg.list_users) {
      db.with_connection([&](sqlite3 *conn) {
        mwt::db::Statement st(conn,
                              "SELECT id, username, display_name, is_admin, created_at, updated_at "
                              "FROM users ORDER BY created_at ASC;");
        std::cout << "Users in " << cfg.db_path << ":\n";
        while (st.step()) {
          std::cout << "- id=" << st.column_text(0) << " username=" << st.column_text(1)
                    << " display_name=" << st.column_text(2)
                    << " is_admin=" << (st.column_int(3) != 0 ? "1" : "0")
                    << " created_at=" << st.column_int64(4)
                    << " updated_at=" << st.column_int64(5) << "\n";
        }
        return 0;
      });
      return 0;
    }

    if (cfg.reset_password) {
      if (cfg.reset_password_username.empty()) throw std::runtime_error("reset username must not be empty");
      if (cfg.reset_password_new_password.empty()) throw std::runtime_error("new password must not be empty");

      const auto now = mwt::util::unix_ms();
      std::string hash = mwt::util::password_hash_pbkdf2_sha256(cfg.reset_password_new_password);

      bool updated = false;
      std::string user_id;
      db.transaction([&](sqlite3 *conn) {
        mwt::db::Statement sel(conn, "SELECT id FROM users WHERE username = ? LIMIT 1;");
        sel.bind_text(1, cfg.reset_password_username);
        if (!sel.step()) return 0;
        user_id = sel.column_text(0);

        {
          mwt::db::Statement up(conn, "UPDATE users SET password_hash = ?, updated_at = ? WHERE id = ?;");
          up.bind_text(1, hash);
          up.bind_int64(2, now);
          up.bind_text(3, user_id);
          up.step();
          updated = sqlite3_changes(conn) > 0;
        }
        {
          // Force re-login for existing sessions.
          mwt::db::Statement del(conn, "DELETE FROM sessions WHERE user_id = ?;");
          del.bind_text(1, user_id);
          del.step();
        }
        return 0;
      });

      if (!updated) {
        std::cerr << "User not found: " << cfg.reset_password_username << "\n";
        return 1;
      }
      std::cout << "Password reset ok for username=" << cfg.reset_password_username
                << " (user_id=" << user_id << ")\n";
      return 0;
    }

    if (cfg.set_admin) {
      if (cfg.set_admin_username.empty()) throw std::runtime_error("username must not be empty");

      const auto now = mwt::util::unix_ms();
      bool updated = false;
      db.transaction([&](sqlite3 *conn) {
        mwt::db::Statement st(conn, "UPDATE users SET is_admin = ?, updated_at = ? WHERE username = ?;");
        st.bind_int(1, cfg.set_admin_value ? 1 : 0);
        st.bind_int64(2, now);
        st.bind_text(3, cfg.set_admin_username);
        st.step();
        updated = sqlite3_changes(conn) > 0;
        return 0;
      });
      if (!updated) {
        std::cerr << "User not found: " << cfg.set_admin_username << "\n";
        return 1;
      }
      std::cout << "Set is_admin=" << (cfg.set_admin_value ? "1" : "0")
                << " ok for username=" << cfg.set_admin_username << "\n";
      return 0;
    }

    httplib::Server server;
    server.set_payload_max_length(static_cast<size_t>(cfg.max_upload_mb) * 1024 * 1024);
    ImportCancelRegistry import_cancel;

    if (cfg.enable_cors) {
      server.set_pre_routing_handler([](const httplib::Request &req, httplib::Response &res) {
        if (req.method == "OPTIONS") {
          res.status = 204;
          res.set_header("Access-Control-Allow-Origin", "*");
          res.set_header("Access-Control-Allow-Methods", "GET,POST,PATCH,DELETE,OPTIONS");
          res.set_header("Access-Control-Allow-Headers", "Content-Type, Authorization");
          res.set_header("Access-Control-Max-Age", "86400");
          return httplib::Server::HandlerResponse::Handled;
        }
        return httplib::Server::HandlerResponse::Unhandled;
      });

      server.set_post_routing_handler([](const httplib::Request &, httplib::Response &res) {
        res.set_header("Access-Control-Allow-Origin", "*");
      });
    }

    server.Get("/api/v1/health", [](const httplib::Request &, httplib::Response &res) {
      mwt::http::set_json(res, 200, {{"status", "ok"}});
    });

    // Best-effort cancel for long-running imports. This endpoint intentionally avoids DB access
    // so it can work even when SQLite is busy.
    server.Post("/api/v1/imports/cancel", [&](const httplib::Request &req, httplib::Response &res) {
      auto body = mwt::http::parse_json_body(req, res);
      if (res.status != -1) return;
      if (!body.is_object()) {
        mwt::http::set_error(res, 400, "bad_request", "JSON body must be object");
        return;
      }
      if (!body.contains("token") || !body["token"].is_string()) {
        mwt::http::set_error(res, 400, "bad_request", "Field 'token' (string) is required");
        return;
      }
      const std::string token = body["token"].get<std::string>();
      if (token.empty() || token.size() > 256) {
        mwt::http::set_error(res, 400, "bad_request", "Invalid token");
        return;
      }
      const bool ok = import_cancel.cancel(token);
      mwt::http::set_json(res, 200, {{"ok", ok}});
    });

    // ---------------- Auth ----------------
    server.Get("/api/v1/auth/bootstrap_needed", [&](const httplib::Request &, httplib::Response &res) {
      const bool needed = !any_users_exist(db);
      mwt::http::set_json(res, 200, {{"needed", needed}});
    });

    server.Post("/api/v1/auth/bootstrap", [&](const httplib::Request &req, httplib::Response &res) {
      if (any_users_exist(db)) {
        mwt::http::set_error(res, 409, "already_initialized", "Users already exist");
        return;
      }

      auto body = mwt::http::parse_json_body(req, res);
      if (res.status != -1) return;
      if (!body.is_object()) {
        mwt::http::set_error(res, 400, "bad_request", "JSON body must be object");
        return;
      }
      if (!body.contains("username") || !body["username"].is_string()) {
        mwt::http::set_error(res, 400, "bad_request", "Field 'username' (string) is required");
        return;
      }
      if (!body.contains("password") || !body["password"].is_string()) {
        mwt::http::set_error(res, 400, "bad_request", "Field 'password' (string) is required");
        return;
      }
      const std::string username = body["username"].get<std::string>();
      const std::string display_name = body.value("display_name", "");
      const std::string password = body["password"].get<std::string>();
      if (username.empty()) {
        mwt::http::set_error(res, 400, "bad_request", "username must not be empty");
        return;
      }
      if (password.empty()) {
        mwt::http::set_error(res, 400, "bad_request", "password must not be empty");
        return;
      }

      const auto now = mwt::util::unix_ms();
      const auto id = mwt::util::uuid_v4();
      const auto api_token = mwt::util::random_hex(32);
      std::string password_hash;
      try {
        password_hash = mwt::util::password_hash_pbkdf2_sha256(password);
      } catch (const std::exception &e) {
        mwt::http::set_error(res, 400, "bad_request", e.what());
        return;
      }

      try {
        db.with_connection([&](sqlite3 *conn) {
          mwt::db::Statement st(
              conn,
              "INSERT INTO users (id, username, display_name, password_hash, is_admin, api_token, created_at, updated_at) "
              "VALUES (?, ?, ?, ?, 1, ?, ?, ?);");
          st.bind_text(1, id);
          st.bind_text(2, username);
          st.bind_text(3, display_name);
          st.bind_text(4, password_hash);
          st.bind_text(5, api_token);
          st.bind_int64(6, now);
          st.bind_int64(7, now);
          st.step();
          return 0;
        });
      } catch (const std::exception &e) {
        mwt::http::set_error(res, 400, "bad_request", e.what());
        return;
      }

      const auto token = create_session_token(db, id);
      mwt::http::set_json(res, 201, {{"token", token},
                                     {"user", {{"id", id},
                                               {"username", username},
                                               {"display_name", display_name},
                                               {"is_admin", true},
                                               {"created_at", now},
                                               {"updated_at", now}}}});
    });

    server.Post("/api/v1/auth/login", [&](const httplib::Request &req, httplib::Response &res) {
      auto body = mwt::http::parse_json_body(req, res);
      if (res.status != -1) return;
      if (!body.is_object() || !body.contains("username") || !body["username"].is_string() ||
          !body.contains("password") || !body["password"].is_string()) {
        mwt::http::set_error(res, 400, "bad_request", "Fields 'username' and 'password' are required");
        return;
      }
      const std::string username = body["username"].get<std::string>();
      const std::string password = body["password"].get<std::string>();

      auto row = db.with_connection([&](sqlite3 *conn) -> std::optional<json> {
        mwt::db::Statement st(
            conn,
            "SELECT id, username, display_name, is_admin, password_hash, created_at, updated_at "
            "FROM users WHERE username = ? LIMIT 1;");
        st.bind_text(1, username);
        if (!st.step()) return std::nullopt;
        return json{{"id", st.column_text(0)},
                    {"username", st.column_text(1)},
                    {"display_name", st.column_text(2)},
                    {"is_admin", st.column_int(3) != 0},
                    {"password_hash", st.column_text(4)},
                    {"created_at", st.column_int64(5)},
                    {"updated_at", st.column_int64(6)}};
      });
      if (!row) {
        mwt::http::set_error(res, 401, "unauthorized", "Invalid username or password");
        return;
      }

      const std::string stored = (*row)["password_hash"].get<std::string>();
      if (stored.empty() || !mwt::util::password_verify_pbkdf2_sha256(password, stored)) {
        mwt::http::set_error(res, 401, "unauthorized", "Invalid username or password");
        return;
      }

      const std::string user_id = (*row)["id"].get<std::string>();
      const auto token = create_session_token(db, user_id);
      mwt::http::set_json(
          res, 200,
          {{"token", token},
           {"user", {{"id", (*row)["id"]},
                     {"username", (*row)["username"]},
                     {"display_name", (*row)["display_name"]},
                     {"is_admin", (*row)["is_admin"]},
                     {"created_at", (*row)["created_at"]},
                     {"updated_at", (*row)["updated_at"]}}}});
    });

    server.Post("/api/v1/auth/logout", [&](const httplib::Request &req, httplib::Response &res) {
      auto u = require_user(db, req, res);
      if (!u) return;
      auto tok = bearer_token(req);
      if (!tok) {
        mwt::http::set_error(res, 401, "unauthorized", "Missing Authorization: Bearer <token>");
        return;
      }
      db.with_connection([&](sqlite3 *conn) {
        mwt::db::Statement st(conn, "DELETE FROM sessions WHERE token = ?;");
        st.bind_text(1, *tok);
        st.step();
        return 0;
      });
      res.status = 204;
    });

    server.Get("/api/v1/me", [&](const httplib::Request &req, httplib::Response &res) {
      auto u = require_user(db, req, res);
      if (!u) return;
      mwt::http::set_json(res, 200, user_to_json(*u));
    });

    // ---------------- Admin: Users ----------------
    server.Get("/api/v1/admin/users", [&](const httplib::Request &req, httplib::Response &res) {
      auto u = require_user(db, req, res);
      if (!u) return;
      if (!u->is_admin) {
        mwt::http::set_error(res, 403, "forbidden", "Admin only");
        return;
      }
      auto items = db.with_connection([&](sqlite3 *conn) {
        json arr = json::array();
        mwt::db::Statement st(conn,
                              "SELECT id, username, display_name, is_admin, created_at, updated_at "
                              "FROM users ORDER BY created_at ASC;");
        while (st.step()) {
          arr.push_back({{"id", st.column_text(0)},
                         {"username", st.column_text(1)},
                         {"display_name", st.column_text(2)},
                         {"is_admin", st.column_int(3) != 0},
                         {"created_at", st.column_int64(4)},
                         {"updated_at", st.column_int64(5)}});
        }
        return arr;
      });
      mwt::http::set_json(res, 200, {{"items", items}});
    });

    server.Post("/api/v1/admin/users", [&](const httplib::Request &req, httplib::Response &res) {
      auto u = require_user(db, req, res);
      if (!u) return;
      if (!u->is_admin) {
        mwt::http::set_error(res, 403, "forbidden", "Admin only");
        return;
      }

      auto body = mwt::http::parse_json_body(req, res);
      if (res.status != -1) return;
      if (!body.is_object()) {
        mwt::http::set_error(res, 400, "bad_request", "JSON body must be object");
        return;
      }
      if (!body.contains("username") || !body["username"].is_string()) {
        mwt::http::set_error(res, 400, "bad_request", "Field 'username' (string) is required");
        return;
      }
      if (!body.contains("password") || !body["password"].is_string()) {
        mwt::http::set_error(res, 400, "bad_request", "Field 'password' (string) is required");
        return;
      }
      const std::string username = body["username"].get<std::string>();
      const std::string display_name = body.value("display_name", "");
      const std::string password = body["password"].get<std::string>();
      const bool is_admin = body.value("is_admin", false);
      if (username.empty()) {
        mwt::http::set_error(res, 400, "bad_request", "username must not be empty");
        return;
      }
      if (password.empty()) {
        mwt::http::set_error(res, 400, "bad_request", "password must not be empty");
        return;
      }

      const auto now = mwt::util::unix_ms();
      const auto id = mwt::util::uuid_v4();
      const auto api_token = mwt::util::random_hex(32);
      std::string password_hash;
      try {
        password_hash = mwt::util::password_hash_pbkdf2_sha256(password);
      } catch (const std::exception &e) {
        mwt::http::set_error(res, 400, "bad_request", e.what());
        return;
      }

      try {
        db.with_connection([&](sqlite3 *conn) {
          mwt::db::Statement st(
              conn,
              "INSERT INTO users (id, username, display_name, password_hash, is_admin, api_token, created_at, updated_at) "
              "VALUES (?, ?, ?, ?, ?, ?, ?, ?);");
          st.bind_text(1, id);
          st.bind_text(2, username);
          st.bind_text(3, display_name);
          st.bind_text(4, password_hash);
          st.bind_int(5, is_admin ? 1 : 0);
          st.bind_text(6, api_token);
          st.bind_int64(7, now);
          st.bind_int64(8, now);
          st.step();
          return 0;
        });
      } catch (const std::exception &e) {
        mwt::http::set_error(res, 400, "bad_request", e.what());
        return;
      }

      mwt::http::set_json(res, 201,
                          {{"id", id},
                           {"username", username},
                           {"display_name", display_name},
                           {"is_admin", is_admin},
                           {"created_at", now},
                           {"updated_at", now}});
    });

    server.Patch(R"(/api/v1/admin/users/([0-9a-fA-F\-]+))",
                 [&](const httplib::Request &req, httplib::Response &res) {
                   auto u = require_user(db, req, res);
                   if (!u) return;
                   if (!u->is_admin) {
                     mwt::http::set_error(res, 403, "forbidden", "Admin only");
                     return;
                   }

                   const std::string user_id = req.matches[1];
                   auto body = mwt::http::parse_json_body(req, res);
                   if (res.status != -1) return;
                   if (!body.is_object()) {
                     mwt::http::set_error(res, 400, "bad_request", "JSON body must be object");
                     return;
                   }

                   auto cur = db.with_connection([&](sqlite3 *conn) -> std::optional<json> {
                     mwt::db::Statement st(
                         conn,
                         "SELECT id, username, display_name, is_admin, password_hash, created_at, updated_at "
                         "FROM users WHERE id = ? LIMIT 1;");
                     st.bind_text(1, user_id);
                     if (!st.step()) return std::nullopt;
                     return json{{"id", st.column_text(0)},
                                 {"username", st.column_text(1)},
                                 {"display_name", st.column_text(2)},
                                 {"is_admin", st.column_int(3) != 0},
                                 {"password_hash", st.column_text(4)},
                                 {"created_at", st.column_int64(5)},
                                 {"updated_at", st.column_int64(6)}};
                   });
                   if (!cur) {
                     mwt::http::set_error(res, 404, "not_found", "User not found");
                     return;
                   }

                   std::string display_name = (*cur)["display_name"].get<std::string>();
                   bool is_admin = (*cur)["is_admin"].get<bool>();
                   std::string password_hash = (*cur)["password_hash"].get<std::string>();

                   if (body.contains("display_name")) {
                     if (!body["display_name"].is_string()) {
                       mwt::http::set_error(res, 400, "bad_request", "display_name must be string");
                       return;
                     }
                     display_name = body["display_name"].get<std::string>();
                   }
                   if (body.contains("is_admin")) {
                     if (!body["is_admin"].is_boolean()) {
                       mwt::http::set_error(res, 400, "bad_request", "is_admin must be boolean");
                       return;
                     }
                     is_admin = body["is_admin"].get<bool>();
                   }
                   if (body.contains("password")) {
                     if (!body["password"].is_string()) {
                       mwt::http::set_error(res, 400, "bad_request", "password must be string");
                       return;
                     }
                     const std::string pw = body["password"].get<std::string>();
                     if (pw.empty()) {
                       mwt::http::set_error(res, 400, "bad_request", "password must not be empty");
                       return;
                     }
                     try {
                       password_hash = mwt::util::password_hash_pbkdf2_sha256(pw);
                     } catch (const std::exception &e) {
                       mwt::http::set_error(res, 400, "bad_request", e.what());
                       return;
                     }
                   }

                   const auto now = mwt::util::unix_ms();
                   db.with_connection([&](sqlite3 *conn) {
                     mwt::db::Statement st(conn,
                                           "UPDATE users SET display_name = ?, is_admin = ?, password_hash = ?, "
                                           "updated_at = ? WHERE id = ?;");
                     st.bind_text(1, display_name);
                     st.bind_int(2, is_admin ? 1 : 0);
                     st.bind_text(3, password_hash);
                     st.bind_int64(4, now);
                     st.bind_text(5, user_id);
                     st.step();
                     return 0;
                   });

                   mwt::http::set_json(res, 200,
                                       {{"id", user_id},
                                        {"username", (*cur)["username"]},
                                        {"display_name", display_name},
                                        {"is_admin", is_admin},
                                        {"created_at", (*cur)["created_at"]},
                                        {"updated_at", now}});
                 });

    server.Delete(R"(/api/v1/admin/users/([0-9a-fA-F\-]+))",
                  [&](const httplib::Request &req, httplib::Response &res) {
                    auto u = require_user(db, req, res);
                    if (!u) return;
                    if (!u->is_admin) {
                      mwt::http::set_error(res, 403, "forbidden", "Admin only");
                      return;
                    }
                    const std::string user_id = req.matches[1];

                    auto changed = db.transaction([&](sqlite3 *conn) {
                      {
                        mwt::db::Statement st(conn, "UPDATE documents SET owner_user_id = NULL WHERE owner_user_id = ?;");
                        st.bind_text(1, user_id);
                        st.step();
                      }
                      {
                        mwt::db::Statement st(conn, "UPDATE images SET owner_user_id = NULL WHERE owner_user_id = ?;");
                        st.bind_text(1, user_id);
                        st.step();
                      }
                      {
                        mwt::db::Statement st(conn, "DELETE FROM users WHERE id = ?;");
                        st.bind_text(1, user_id);
                        st.step();
                      }
                      return sqlite3_changes(conn);
                    });

                    if (changed == 0) {
                      mwt::http::set_error(res, 404, "not_found", "User not found");
                      return;
                    }
                    res.status = 204;
                  });

    // ---------------- Documents ----------------
    server.Post("/api/v1/documents", [&](const httplib::Request &req, httplib::Response &res) {
      auto u = require_user(db, req, res);
      if (!u) return;
      auto body = mwt::http::parse_json_body(req, res);
      if (res.status != -1) return;
      if (!body.is_object() || !body.contains("name") || !body["name"].is_string()) {
        mwt::http::set_error(res, 400, "bad_request", "Field 'name' (string) is required");
        return;
      }

      const auto now = mwt::util::unix_ms();
      const auto id = mwt::util::uuid_v4();
      const std::string name = body["name"].get<std::string>();

      db.with_connection([&](sqlite3 *conn) {
        mwt::db::Statement st(
            conn,
            "INSERT INTO documents (id, owner_user_id, name, created_at, updated_at) VALUES (?, ?, ?, ?, ?);");
        st.bind_text(1, id);
        st.bind_text(2, u->id);
        st.bind_text(3, name);
        st.bind_int64(4, now);
        st.bind_int64(5, now);
        st.step();
        return 0;
      });

      mwt::http::set_json(res, 201,
                          {{"id", id}, {"name", name}, {"created_at", now}, {"updated_at", now}});
    });

    server.Get("/api/v1/documents", [&](const httplib::Request &req, httplib::Response &res) {
      auto u = require_user(db, req, res);
      if (!u) return;
      auto out = db.with_connection([&](sqlite3 *conn) {
        json arr = json::array();
        const char *sql =
            u->is_admin
                ? "SELECT id, name, created_at, updated_at FROM documents "
                  "WHERE owner_user_id = ? OR owner_user_id IS NULL OR owner_user_id = '' "
                  "ORDER BY created_at ASC;"
                : "SELECT id, name, created_at, updated_at FROM documents "
                  "WHERE owner_user_id = ? "
                  "ORDER BY created_at ASC;";
        mwt::db::Statement st(conn, sql);
        st.bind_text(1, u->id);
        while (st.step()) {
          arr.push_back({{"id", st.column_text(0)},
                         {"name", st.column_text(1)},
                         {"created_at", st.column_int64(2)},
                         {"updated_at", st.column_int64(3)}});
        }
        return arr;
      });
      mwt::http::set_json(res, 200, {{"items", out}});
    });

    server.Get(R"(/api/v1/documents/([0-9a-fA-F\-]+))",
               [&](const httplib::Request &req, httplib::Response &res) {
                 auto u = require_user(db, req, res);
                 if (!u) return;
                 const std::string doc_id = req.matches[1];
                 auto item = db.with_connection([&](sqlite3 *conn) -> std::optional<json> {
                   const char *sql =
                       u->is_admin
                           ? "SELECT id, name, created_at, updated_at FROM documents "
                             "WHERE id = ? AND (owner_user_id = ? OR owner_user_id IS NULL OR owner_user_id = '') "
                             "LIMIT 1;"
                           : "SELECT id, name, created_at, updated_at FROM documents "
                             "WHERE id = ? AND owner_user_id = ? "
                             "LIMIT 1;";
                   mwt::db::Statement st(conn, sql);
                   st.bind_text(1, doc_id);
                   st.bind_text(2, u->id);
                   if (!st.step()) return std::nullopt;
                   return json{{"id", st.column_text(0)},
                               {"name", st.column_text(1)},
                               {"created_at", st.column_int64(2)},
                               {"updated_at", st.column_int64(3)}};
                 });
                 if (!item) {
                   mwt::http::set_error(res, 404, "not_found", "Document not found");
                   return;
                 }
                 mwt::http::set_json(res, 200, *item);
               });

    server.Patch(R"(/api/v1/documents/([0-9a-fA-F\-]+))",
                 [&](const httplib::Request &req, httplib::Response &res) {
                   auto u = require_user(db, req, res);
                   if (!u) return;
                   const std::string doc_id = req.matches[1];
                   auto body = mwt::http::parse_json_body(req, res);
                   if (res.status != -1) return;
                   if (!body.is_object() || !body.contains("name") || !body["name"].is_string()) {
                     mwt::http::set_error(res, 400, "bad_request",
                                          "Field 'name' (string) is required");
                     return;
                   }
                   const auto now = mwt::util::unix_ms();
                   const std::string name = body["name"].get<std::string>();

                   auto changed = db.with_connection([&](sqlite3 *conn) {
                     const char *sql =
                         u->is_admin
                             ? "UPDATE documents SET name = ?, updated_at = ? "
                               "WHERE id = ? AND (owner_user_id = ? OR owner_user_id IS NULL OR owner_user_id = '');"
                             : "UPDATE documents SET name = ?, updated_at = ? "
                               "WHERE id = ? AND owner_user_id = ?;";
                     mwt::db::Statement st(conn, sql);
                     st.bind_text(1, name);
                     st.bind_int64(2, now);
                     st.bind_text(3, doc_id);
                     st.bind_text(4, u->id);
                     st.step();
                     return sqlite3_changes(conn);
                   });
                   if (changed == 0) {
                     mwt::http::set_error(res, 404, "not_found", "Document not found");
                     return;
                   }
                   mwt::http::set_json(res, 200, {{"id", doc_id}, {"name", name}, {"updated_at", now}});
                 });

    server.Delete(R"(/api/v1/documents/([0-9a-fA-F\-]+))",
                  [&](const httplib::Request &req, httplib::Response &res) {
                    auto u = require_user(db, req, res);
                    if (!u) return;
                    const std::string doc_id = req.matches[1];
                    auto changed = db.with_connection([&](sqlite3 *conn) {
                      const char *sql =
                          u->is_admin
                              ? "DELETE FROM documents WHERE id = ? AND "
                                "(owner_user_id = ? OR owner_user_id IS NULL OR owner_user_id = '');"
                              : "DELETE FROM documents WHERE id = ? AND owner_user_id = ?;";
                      mwt::db::Statement st(conn, sql);
                      st.bind_text(1, doc_id);
                      st.bind_text(2, u->id);
                      st.step();
                      return sqlite3_changes(conn);
                    });
                    if (changed == 0) {
                      mwt::http::set_error(res, 404, "not_found", "Document not found");
                      return;
                    }
                    res.status = 204;
                  });

    // ---------------- Tables ----------------
    server.Post(R"(/api/v1/documents/([0-9a-fA-F\-]+)/tables)",
                [&](const httplib::Request &req, httplib::Response &res) {
                  auto u = require_user(db, req, res);
                  if (!u) return;
                  const std::string doc_id = req.matches[1];
                  auto body = mwt::http::parse_json_body(req, res);
                  if (res.status != -1) return;
                  if (!body.is_object() || !body.contains("name") || !body["name"].is_string()) {
                    mwt::http::set_error(res, 400, "bad_request",
                                         "Field 'name' (string) is required");
                    return;
                  }
                  const std::string name = body["name"].get<std::string>();

                  // Ensure document exists
                  auto doc_ok = db.with_connection([&](sqlite3 *conn) {
                    const char *sql =
                        u->is_admin
                            ? "SELECT 1 FROM documents WHERE id = ? AND "
                              "(owner_user_id = ? OR owner_user_id IS NULL OR owner_user_id = '') "
                              "LIMIT 1;"
                            : "SELECT 1 FROM documents WHERE id = ? AND owner_user_id = ? LIMIT 1;";
                    mwt::db::Statement st(conn, sql);
                    st.bind_text(1, doc_id);
                    st.bind_text(2, u->id);
                    return st.step();
                  });
                  if (!doc_ok) {
                    mwt::http::set_error(res, 404, "not_found", "Document not found");
                    return;
                  }

                  const auto now = mwt::util::unix_ms();
                  const auto table_id = mwt::util::uuid_v4();

                  db.with_connection([&](sqlite3 *conn) {
                    mwt::db::Statement st(
                        conn,
                        "INSERT INTO tables (id, document_id, name, created_at, updated_at) "
                        "VALUES (?, ?, ?, ?, ?);");
                    st.bind_text(1, table_id);
                    st.bind_text(2, doc_id);
                    st.bind_text(3, name);
                    st.bind_int64(4, now);
                    st.bind_int64(5, now);
                    st.step();
                    return 0;
                  });

                  mwt::http::set_json(res, 201,
                                      {{"id", table_id},
                                       {"document_id", doc_id},
                                       {"name", name},
                                       {"created_at", now},
                                       {"updated_at", now}});
                });

    server.Get(R"(/api/v1/documents/([0-9a-fA-F\-]+)/tables)",
               [&](const httplib::Request &req, httplib::Response &res) {
                 auto u = require_user(db, req, res);
                 if (!u) return;
                 const std::string doc_id = req.matches[1];
                 auto doc_ok = db.with_connection([&](sqlite3 *conn) {
                   const char *sql =
                       u->is_admin
                           ? "SELECT 1 FROM documents WHERE id = ? AND "
                             "(owner_user_id = ? OR owner_user_id IS NULL OR owner_user_id = '') "
                             "LIMIT 1;"
                           : "SELECT 1 FROM documents WHERE id = ? AND owner_user_id = ? LIMIT 1;";
                   mwt::db::Statement st(conn, sql);
                   st.bind_text(1, doc_id);
                   st.bind_text(2, u->id);
                   return st.step();
                 });
                 if (!doc_ok) {
                   mwt::http::set_error(res, 404, "not_found", "Document not found");
                   return;
                 }

                 auto items = db.with_connection([&](sqlite3 *conn) {
                   json arr = json::array();
                   mwt::db::Statement st(
                       conn,
                       "SELECT id, document_id, name, created_at, updated_at FROM tables WHERE "
                       "document_id = ?;");
                   st.bind_text(1, doc_id);
                   while (st.step()) {
                     arr.push_back({{"id", st.column_text(0)},
                                    {"document_id", st.column_text(1)},
                                    {"name", st.column_text(2)},
                                    {"created_at", st.column_int64(3)},
                                    {"updated_at", st.column_int64(4)}});
                   }
                   return arr;
                 });
                 mwt::http::set_json(res, 200, {{"items", items}});
               });

    server.Get(R"(/api/v1/tables/([0-9a-fA-F\-]+))",
               [&](const httplib::Request &req, httplib::Response &res) {
                 auto u = require_user(db, req, res);
                 if (!u) return;
                 const std::string table_id = req.matches[1];
                 auto item = db.with_connection([&](sqlite3 *conn) -> std::optional<json> {
                   const char *sql =
                       u->is_admin
                           ? "SELECT t.id, t.document_id, t.name, t.created_at, t.updated_at "
                             "FROM tables t JOIN documents d ON d.id = t.document_id "
                             "WHERE t.id = ? AND (d.owner_user_id = ? OR d.owner_user_id IS NULL OR d.owner_user_id = "
                             "'') LIMIT 1;"
                           : "SELECT t.id, t.document_id, t.name, t.created_at, t.updated_at "
                             "FROM tables t JOIN documents d ON d.id = t.document_id "
                             "WHERE t.id = ? AND d.owner_user_id = ? LIMIT 1;";
                   mwt::db::Statement st(conn, sql);
                   st.bind_text(1, table_id);
                   st.bind_text(2, u->id);
                   if (!st.step()) return std::nullopt;
                   return json{{"id", st.column_text(0)},
                               {"document_id", st.column_text(1)},
                               {"name", st.column_text(2)},
                               {"created_at", st.column_int64(3)},
                               {"updated_at", st.column_int64(4)}};
                 });
                 if (!item) {
                   mwt::http::set_error(res, 404, "not_found", "Table not found");
                   return;
                 }
                 mwt::http::set_json(res, 200, *item);
               });

    server.Patch(R"(/api/v1/tables/([0-9a-fA-F\-]+))",
                 [&](const httplib::Request &req, httplib::Response &res) {
                   auto u = require_user(db, req, res);
                   if (!u) return;
                   const std::string table_id = req.matches[1];
                   auto body = mwt::http::parse_json_body(req, res);
                   if (res.status != -1) return;
                   if (!body.is_object() || !body.contains("name") || !body["name"].is_string()) {
                     mwt::http::set_error(res, 400, "bad_request",
                                          "Field 'name' (string) is required");
                     return;
                   }
                   const auto now = mwt::util::unix_ms();
                   const std::string name = body["name"].get<std::string>();
                   auto changed = db.with_connection([&](sqlite3 *conn) {
                     const char *sql =
                         u->is_admin
                             ? "UPDATE tables SET name = ?, updated_at = ? WHERE id = ? AND document_id IN "
                               "(SELECT id FROM documents WHERE owner_user_id = ? OR owner_user_id IS NULL OR "
                               "owner_user_id = '');"
                             : "UPDATE tables SET name = ?, updated_at = ? WHERE id = ? AND document_id IN "
                               "(SELECT id FROM documents WHERE owner_user_id = ?);";
                     mwt::db::Statement st(conn, sql);
                     st.bind_text(1, name);
                     st.bind_int64(2, now);
                     st.bind_text(3, table_id);
                     st.bind_text(4, u->id);
                     st.step();
                     return sqlite3_changes(conn);
                   });
                   if (changed == 0) {
                     mwt::http::set_error(res, 404, "not_found", "Table not found");
                     return;
                   }
                   mwt::http::set_json(res, 200, {{"id", table_id}, {"name", name}, {"updated_at", now}});
                 });

    server.Delete(R"(/api/v1/tables/([0-9a-fA-F\-]+))",
                  [&](const httplib::Request &req, httplib::Response &res) {
                    auto u = require_user(db, req, res);
                    if (!u) return;
                    const std::string table_id = req.matches[1];
                    auto changed = db.with_connection([&](sqlite3 *conn) {
                      const char *sql =
                          u->is_admin
                              ? "DELETE FROM tables WHERE id = ? AND document_id IN "
                                "(SELECT id FROM documents WHERE owner_user_id = ? OR owner_user_id IS NULL OR "
                                "owner_user_id = '');"
                              : "DELETE FROM tables WHERE id = ? AND document_id IN "
                                "(SELECT id FROM documents WHERE owner_user_id = ?);";
                      mwt::db::Statement st(conn, sql);
                      st.bind_text(1, table_id);
                      st.bind_text(2, u->id);
                      st.step();
                      return sqlite3_changes(conn);
                    });
                    if (changed == 0) {
                      mwt::http::set_error(res, 404, "not_found", "Table not found");
                      return;
                    }
                    res.status = 204;
                  });

    // ---------------- Fields ----------------
    server.Post(R"(/api/v1/tables/([0-9a-fA-F\-]+)/fields)",
                [&](const httplib::Request &req, httplib::Response &res) {
                  auto u = require_user(db, req, res);
                  if (!u) return;
                  const std::string table_id = req.matches[1];
                  if (!can_access_table(db, *u, table_id)) {
                    mwt::http::set_error(res, 404, "not_found", "Table not found");
                    return;
                  }

                  auto body = mwt::http::parse_json_body(req, res);
                  if (res.status != -1) return;
                  if (!body.is_object()) {
                    mwt::http::set_error(res, 400, "bad_request", "JSON body must be object");
                    return;
                  }

                  if (!body.contains("name") || !body["name"].is_string()) {
                    mwt::http::set_error(res, 400, "bad_request", "Field 'name' (string) is required");
                    return;
                  }
                  if (!body.contains("type") || !body["type"].is_string()) {
                    mwt::http::set_error(res, 400, "bad_request", "Field 'type' (string) is required");
                    return;
                  }
                  const std::string name = body["name"].get<std::string>();
                  const std::string type = body["type"].get<std::string>();
                  const bool is_required = body.value("is_required", false);
                  const json options = body.value("options", json::object());

                  if (!is_allowed_field_type(type)) {
                    mwt::http::set_error(res, 400, "bad_request", "Unsupported field type");
                    return;
                  }

                  if ((type == "enum_single" || type == "enum_multi")) {
                    if (!options.is_object() || !options.contains("choices") || !options["choices"].is_array()) {
                      mwt::http::set_error(res, 400, "bad_request", "Enum field requires options.choices (array)");
                      return;
                    }
                    for (const auto &c : options["choices"]) {
                      if (!c.is_string()) {
                        mwt::http::set_error(res, 400, "bad_request", "Enum choices must be string array");
                        return;
                      }
                    }
                  }

                  if (type == "link") {
                    if (!options.is_object() || !options.contains("target_table_id") ||
                        !options["target_table_id"].is_string()) {
                      mwt::http::set_error(res, 400, "bad_request",
                                           "Link field requires options.target_table_id (string)");
                      return;
                    }
                    const std::string target_table_id = options["target_table_id"].get<std::string>();
                    if (!can_access_table(db, *u, target_table_id)) {
                      mwt::http::set_error(res, 400, "bad_request", "target_table_id not found");
                      return;
                    }
                    auto doc1 = table_document_id(db, table_id);
                    auto doc2 = table_document_id(db, target_table_id);
                    if (!doc1 || !doc2 || *doc1 != *doc2) {
                      mwt::http::set_error(res, 400, "bad_request",
                                           "Link target table must be in the same document");
                      return;
                    }
                  }

                  const auto now = mwt::util::unix_ms();
                  const auto field_id = mwt::util::uuid_v4();
                  const std::string options_json = options.dump();

                  try {
                    db.with_connection([&](sqlite3 *conn) {
                      mwt::db::Statement st(
                          conn,
                          "INSERT INTO fields (id, table_id, name, type, is_required, options_json, "
                          "created_at, updated_at) VALUES (?, ?, ?, ?, ?, ?, ?, ?);");
                      st.bind_text(1, field_id);
                      st.bind_text(2, table_id);
                      st.bind_text(3, name);
                      st.bind_text(4, type);
                      st.bind_int(5, is_required ? 1 : 0);
                      st.bind_text(6, options_json);
                      st.bind_int64(7, now);
                      st.bind_int64(8, now);
                      st.step();
                      return 0;
                    });
                  } catch (const std::exception &e) {
                    mwt::http::set_error(res, 400, "bad_request", e.what());
                    return;
                  }

                  FieldDef f{field_id, table_id, name, type, is_required, options};
                  mwt::http::set_json(res, 201, field_to_json(f));
                });

    server.Get(R"(/api/v1/tables/([0-9a-fA-F\-]+)/fields)",
               [&](const httplib::Request &req, httplib::Response &res) {
                 auto u = require_user(db, req, res);
                 if (!u) return;
                 const std::string table_id = req.matches[1];
                 if (!can_access_table(db, *u, table_id)) {
                   mwt::http::set_error(res, 404, "not_found", "Table not found");
                   return;
                 }
                 auto items = db.with_connection([&](sqlite3 *conn) {
                   json arr = json::array();
                   mwt::db::Statement st(conn,
                                         "SELECT id, table_id, name, type, is_required, options_json "
                                         "FROM fields WHERE table_id = ? ORDER BY created_at ASC;");
                   st.bind_text(1, table_id);
                   while (st.step()) {
                     json opts = json::parse(st.column_text(5), nullptr, false);
                     if (opts.is_discarded()) opts = json::object();
                     FieldDef f{st.column_text(0), st.column_text(1), st.column_text(2),
                                st.column_text(3), st.column_int(4) != 0, opts};
                     arr.push_back(field_to_json(f));
                   }
                   return arr;
                 });
                 mwt::http::set_json(res, 200, {{"items", items}});
               });

    server.Get(R"(/api/v1/fields/([0-9a-fA-F\-]+))",
               [&](const httplib::Request &req, httplib::Response &res) {
                 auto u = require_user(db, req, res);
                 if (!u) return;
                 const std::string field_id = req.matches[1];
                 if (!can_access_field(db, *u, field_id)) {
                   mwt::http::set_error(res, 404, "not_found", "Field not found");
                   return;
                 }
                 auto item = db.with_connection([&](sqlite3 *conn) -> std::optional<json> {
                   mwt::db::Statement st(conn,
                                         "SELECT id, table_id, name, type, is_required, options_json "
                                         "FROM fields WHERE id = ? LIMIT 1;");
                   st.bind_text(1, field_id);
                   if (!st.step()) return std::nullopt;
                   json opts = json::parse(st.column_text(5), nullptr, false);
                   if (opts.is_discarded()) opts = json::object();
                   FieldDef f{st.column_text(0), st.column_text(1), st.column_text(2),
                              st.column_text(3), st.column_int(4) != 0, opts};
                   return field_to_json(f);
                 });
                 if (!item) {
                   mwt::http::set_error(res, 404, "not_found", "Field not found");
                   return;
                 }
                 mwt::http::set_json(res, 200, *item);
               });

    server.Patch(R"(/api/v1/fields/([0-9a-fA-F\-]+))",
                 [&](const httplib::Request &req, httplib::Response &res) {
                   auto u = require_user(db, req, res);
                   if (!u) return;
                   const std::string field_id = req.matches[1];
                   if (!can_access_field(db, *u, field_id)) {
                     mwt::http::set_error(res, 404, "not_found", "Field not found");
                     return;
                   }
                   auto body = mwt::http::parse_json_body(req, res);
                   if (res.status != -1) return;
                   if (!body.is_object()) {
                     mwt::http::set_error(res, 400, "bad_request", "JSON body must be object");
                     return;
                   }

                   auto current = db.with_connection([&](sqlite3 *conn) -> std::optional<FieldDef> {
                     mwt::db::Statement st(conn,
                                           "SELECT id, table_id, name, type, is_required, options_json "
                                           "FROM fields WHERE id = ? LIMIT 1;");
                     st.bind_text(1, field_id);
                     if (!st.step()) return std::nullopt;
                     json opts = json::parse(st.column_text(5), nullptr, false);
                     if (opts.is_discarded()) opts = json::object();
                     FieldDef f{st.column_text(0), st.column_text(1), st.column_text(2),
                                st.column_text(3), st.column_int(4) != 0, opts};
                     return f;
                   });
                   if (!current) {
                     mwt::http::set_error(res, 404, "not_found", "Field not found");
                     return;
                   }

	                   std::string new_name = current->name;
	                   std::string new_type = current->type;
	                   bool new_required = current->is_required;
	                   json new_options = current->options;
	                   bool clear_values = false;

                   if (body.contains("name")) {
                     if (!body["name"].is_string()) {
                       mwt::http::set_error(res, 400, "bad_request", "name must be string");
                       return;
                     }
                     new_name = body["name"].get<std::string>();
                   }
	                   if (body.contains("is_required")) {
	                     if (!body["is_required"].is_boolean()) {
	                       mwt::http::set_error(res, 400, "bad_request", "is_required must be boolean");
	                       return;
	                     }
	                     new_required = body["is_required"].get<bool>();
	                   }
	                   if (body.contains("type")) {
	                     if (!body["type"].is_string()) {
	                       mwt::http::set_error(res, 400, "bad_request", "type must be string");
	                       return;
	                     }
	                     new_type = body["type"].get<std::string>();
	                   }
	                   if (body.contains("options")) {
	                     if (!body["options"].is_object()) {
	                       mwt::http::set_error(res, 400, "bad_request", "options must be object");
	                       return;
	                     }
	                     new_options = body["options"];
	                   }
	                   if (body.contains("clear_values")) {
	                     if (!body["clear_values"].is_boolean()) {
	                       mwt::http::set_error(res, 400, "bad_request", "clear_values must be boolean");
	                       return;
	                     }
	                     clear_values = body["clear_values"].get<bool>();
	                   }

	                   if (!is_allowed_field_type(new_type)) {
	                     mwt::http::set_error(res, 400, "bad_request", "Unsupported field type");
	                     return;
	                   }

	                   const bool type_changed = new_type != current->type;
	                   if (type_changed && !clear_values) {
	                     mwt::http::set_error(res, 400, "bad_request",
	                                          "Changing field type requires clear_values=true (will clear this field's values)");
	                     return;
	                   }

	                   // Re-validate options for enum/link based on *new_type*.
	                   if ((new_type == "enum_single" || new_type == "enum_multi")) {
	                     if (!new_options.contains("choices") || !new_options["choices"].is_array()) {
	                       mwt::http::set_error(res, 400, "bad_request",
	                                            "Enum field requires options.choices (array)");
	                       return;
	                     }
	                     for (const auto &c : new_options["choices"]) {
	                       if (!c.is_string()) {
	                         mwt::http::set_error(res, 400, "bad_request", "Enum choices must be string array");
	                         return;
	                       }
	                     }
	                   }
	                   if (new_type == "link") {
	                     if (!new_options.contains("target_table_id") ||
	                         !new_options["target_table_id"].is_string()) {
	                       mwt::http::set_error(res, 400, "bad_request",
	                                            "Link field requires options.target_table_id (string)");
                       return;
                     }
                     const std::string target_table_id = new_options["target_table_id"].get<std::string>();
                     if (!can_access_table(db, *u, target_table_id)) {
                       mwt::http::set_error(res, 400, "bad_request", "target_table_id not found");
                       return;
                     }
	                     auto doc1 = table_document_id(db, current->table_id);
	                     auto doc2 = table_document_id(db, target_table_id);
	                     if (!doc1 || !doc2 || *doc1 != *doc2) {
	                       mwt::http::set_error(res, 400, "bad_request",
	                                            "Link target table must be in the same document");
	                       return;
	                     }
	                     if (new_options.contains("multi") && !new_options["multi"].is_boolean()) {
	                       mwt::http::set_error(res, 400, "bad_request", "Link options.multi must be boolean");
	                       return;
	                     }
	                   }

	                   const auto now = mwt::util::unix_ms();
	                   try {
	                     db.transaction([&](sqlite3 *conn) {
	                       if (type_changed && clear_values) {
	                         mwt::db::Statement st_del(conn, "DELETE FROM record_values WHERE field_id = ?;");
	                         st_del.bind_text(1, field_id);
	                         st_del.step();
	                       }

	                       mwt::db::Statement st(
	                           conn,
	                           "UPDATE fields SET name = ?, type = ?, is_required = ?, options_json = ?, updated_at = ? "
	                           "WHERE id = ?;");
	                       st.bind_text(1, new_name);
	                       st.bind_text(2, new_type);
	                       st.bind_int(3, new_required ? 1 : 0);
	                       st.bind_text(4, new_options.dump());
	                       st.bind_int64(5, now);
	                       st.bind_text(6, field_id);
	                       st.step();
	                       return 0;
	                     });
	                   } catch (const std::exception &e) {
	                     mwt::http::set_error(res, 400, "bad_request", e.what());
	                     return;
	                   }

	                   current->name = new_name;
	                   current->type = new_type;
	                   current->is_required = new_required;
	                   current->options = new_options;
	                   mwt::http::set_json(res, 200, field_to_json(*current));
	                 });

    server.Delete(R"(/api/v1/fields/([0-9a-fA-F\-]+))",
                  [&](const httplib::Request &req, httplib::Response &res) {
                    auto u = require_user(db, req, res);
                    if (!u) return;
                    const std::string field_id = req.matches[1];
                    if (!can_access_field(db, *u, field_id)) {
                      mwt::http::set_error(res, 404, "not_found", "Field not found");
                      return;
                    }
                    auto changed = db.with_connection([&](sqlite3 *conn) {
                      mwt::db::Statement st(conn, "DELETE FROM fields WHERE id = ?;");
                      st.bind_text(1, field_id);
                      st.step();
                      return sqlite3_changes(conn);
                    });
                    if (changed == 0) {
                      mwt::http::set_error(res, 404, "not_found", "Field not found");
                      return;
                    }
                    res.status = 204;
                  });

    // ---------------- Records ----------------
    server.Post(R"(/api/v1/tables/([0-9a-fA-F\-]+)/records)",
                [&](const httplib::Request &req, httplib::Response &res) {
                  auto u = require_user(db, req, res);
                  if (!u) return;
                  const std::string table_id = req.matches[1];
                  if (!can_access_table(db, *u, table_id)) {
                    mwt::http::set_error(res, 404, "not_found", "Table not found");
                    return;
                  }
                  const auto fields = load_fields_for_table(db, table_id);

                  auto body = mwt::http::parse_json_body(req, res);
                  if (res.status != -1) return;
                  if (!body.is_object()) {
                    mwt::http::set_error(res, 400, "bad_request", "JSON body must be object");
                    return;
                  }
                  json values = body.value("values", json::object());
                  if (!values.is_object()) {
                    mwt::http::set_error(res, 400, "bad_request", "values must be object");
                    return;
                  }

                  // Required fields check (only for creation).
                  for (const auto &kv : fields) {
                    const auto &f = kv.second;
                    if (!f.is_required) continue;
                    if (!values.contains(f.id) || values[f.id].is_null()) {
                      mwt::http::set_error(res, 400, "bad_request",
                                           "Missing required field: " + f.name);
                      return;
                    }
                  }

                  // Validate each provided value.
                  for (auto it = values.begin(); it != values.end(); ++it) {
                    const std::string field_id = it.key();
                    auto f_it = fields.find(field_id);
                    if (f_it == fields.end()) {
                      mwt::http::set_error(res, 400, "bad_request",
                                           "Unknown field_id: " + field_id);
                      return;
                    }
                    const FieldDef &f = f_it->second;
                    auto err = validate_value(f, it.value());
                    if (err) {
                      mwt::http::set_error(res, 400, "bad_request",
                                           "Invalid value for field '" + f.name + "': " + *err);
                      return;
                    }

                    // Extra existence checks.
                    if (!it.value().is_null() && f.type == "image") {
                      if (it.value().is_string()) {
                        const std::string img_id = it.value().get<std::string>();
                        if (!can_access_image(db, *u, img_id)) {
                          mwt::http::set_error(res, 400, "bad_request",
                                               "Image not found: " + img_id);
                          return;
                        }
                      } else if (it.value().is_array()) {
                        for (const auto &v : it.value()) {
                          if (!v.is_string()) continue;
                          const std::string img_id = v.get<std::string>();
                          if (!can_access_image(db, *u, img_id)) {
                            mwt::http::set_error(res, 400, "bad_request",
                                                 "Image not found: " + img_id);
                            return;
                          }
                        }
                      }
                    }
                    if (!it.value().is_null() && f.type == "link") {
                      const std::string target_table = f.options.value("target_table_id", "");
                      if (target_table.empty()) {
                        mwt::http::set_error(res, 400, "bad_request",
                                             "Link field missing target_table_id");
                        return;
                      }
                      const bool multi = f.options.value("multi", false);
                      if (!multi) {
                        const std::string rid = it.value().get<std::string>();
                        if (!record_exists_in_table(db, target_table, rid)) {
                          mwt::http::set_error(res, 400, "bad_request",
                                               "Linked record not found: " + rid);
                          return;
                        }
                      } else {
                        for (const auto &rid_v : it.value()) {
                          const std::string rid = rid_v.get<std::string>();
                          if (!record_exists_in_table(db, target_table, rid)) {
                            mwt::http::set_error(res, 400, "bad_request",
                                                 "Linked record not found: " + rid);
                            return;
                          }
                        }
                      }
                    }
                  }

                  const auto now = mwt::util::unix_ms();
                  const auto record_id = mwt::util::uuid_v4();

                  db.transaction([&](sqlite3 *conn) {
                    {
                      mwt::db::Statement st(conn,
                                            "INSERT INTO records (id, table_id, created_at, updated_at) "
                                            "VALUES (?, ?, ?, ?);");
                      st.bind_text(1, record_id);
                      st.bind_text(2, table_id);
                      st.bind_int64(3, now);
                      st.bind_int64(4, now);
                      st.step();
                    }
                    {
                      mwt::db::Statement st(conn,
                                            "INSERT INTO record_values (record_id, field_id, value_json, "
                                            "updated_at) VALUES (?, ?, ?, ?);");
                      for (auto it = values.begin(); it != values.end(); ++it) {
                        if (it.value().is_null()) continue;
                        st.bind_text(1, record_id);
                        st.bind_text(2, it.key());
                        st.bind_text(3, it.value().dump());
                        st.bind_int64(4, now);
                        st.step();
                        st.reset();
                      }
                    }
                    return 0;
                  });

                  mwt::http::set_json(res, 201,
                                      {{"id", record_id},
                                       {"table_id", table_id},
                                       {"created_at", now},
                                       {"updated_at", now},
                                       {"values", values}});
                });

    server.Get(R"(/api/v1/tables/([0-9a-fA-F\-]+)/records)",
               [&](const httplib::Request &req, httplib::Response &res) {
                 auto u = require_user(db, req, res);
                 if (!u) return;
                 const std::string table_id = req.matches[1];
                 if (!can_access_table(db, *u, table_id)) {
                   mwt::http::set_error(res, 404, "not_found", "Table not found");
                   return;
                 }
	                 const int limit = mwt::http::parse_int_param(req, "limit", 50, 1, 200);
	                 const int offset = mwt::http::parse_int_param(req, "offset", 0, 0, 1'000'000);

	                 const auto page = db.with_connection([&](sqlite3 *conn) {
	                   return mwt::app::list_table_records(conn, table_id, limit, offset);
	                 });

	                 mwt::http::set_json(res, 200,
	                                     {{"items", page.items},
	                                      {"limit", limit},
	                                      {"offset", offset},
	                                      {"total", page.total}});
	               });

    server.Post(R"(/api/v1/tables/([0-9a-fA-F\-]+)/truncate)",
                [&](const httplib::Request &req, httplib::Response &res) {
                  auto u = require_user(db, req, res);
                  if (!u) return;
                  const std::string table_id = req.matches[1];
                  if (!can_access_table(db, *u, table_id)) {
                    mwt::http::set_error(res, 404, "not_found", "Table not found");
                    return;
                  }

                  const int deleted = db.transaction([&](sqlite3 *conn) -> int {
                    mwt::db::Statement st(conn, "DELETE FROM records WHERE table_id = ?;");
                    st.bind_text(1, table_id);
                    st.step();
                    return sqlite3_changes(conn);
                  });

                  mwt::http::set_json(res, 200, {{"deleted", deleted}});
                });

    server.Get(R"(/api/v1/records/([0-9a-fA-F\-]+))",
               [&](const httplib::Request &req, httplib::Response &res) {
                 auto u = require_user(db, req, res);
                 if (!u) return;
                 const std::string record_id = req.matches[1];
                 if (!can_access_record(db, *u, record_id)) {
                   mwt::http::set_error(res, 404, "not_found", "Record not found");
                   return;
                 }
                 auto item = db.with_connection([&](sqlite3 *conn) -> std::optional<json> {
                   mwt::db::Statement st(conn,
                                         "SELECT id, table_id, created_at, updated_at FROM records "
                                         "WHERE id = ? LIMIT 1;");
                   st.bind_text(1, record_id);
                   if (!st.step()) return std::nullopt;
                   json rec = {{"id", st.column_text(0)},
                               {"table_id", st.column_text(1)},
                               {"created_at", st.column_int64(2)},
                               {"updated_at", st.column_int64(3)},
                               {"values", json::object()}};

                   mwt::db::Statement st2(conn,
                                          "SELECT field_id, value_json FROM record_values WHERE record_id = ?;");
                   st2.bind_text(1, record_id);
                   while (st2.step()) {
                     json v = json::parse(st2.column_text(1), nullptr, false);
                     if (v.is_discarded()) v = nullptr;
                     rec["values"][st2.column_text(0)] = v;
                   }
                   return rec;
                 });
                 if (!item) {
                   mwt::http::set_error(res, 404, "not_found", "Record not found");
                   return;
                 }
                 mwt::http::set_json(res, 200, *item);
               });

    server.Patch(R"(/api/v1/records/([0-9a-fA-F\-]+))",
                 [&](const httplib::Request &req, httplib::Response &res) {
                   auto u = require_user(db, req, res);
                   if (!u) return;
                   const std::string record_id = req.matches[1];
                   auto body = mwt::http::parse_json_body(req, res);
                   if (res.status != -1) return;
                   if (!body.is_object()) {
                     mwt::http::set_error(res, 400, "bad_request", "JSON body must be object");
                     return;
                   }
                   json values = body.value("values", json::object());
                   if (!values.is_object()) {
                     mwt::http::set_error(res, 400, "bad_request", "values must be object");
                     return;
                   }

                   auto table_id_opt = record_table_id(db, record_id);
                   if (!table_id_opt) {
                     mwt::http::set_error(res, 404, "not_found", "Record not found");
                     return;
                   }
                   const std::string table_id = *table_id_opt;
                   if (!can_access_table(db, *u, table_id)) {
                     mwt::http::set_error(res, 404, "not_found", "Record not found");
                     return;
                   }
                   const auto fields = load_fields_for_table(db, table_id);

                   // Validate each provided value.
                   for (auto it = values.begin(); it != values.end(); ++it) {
                     const std::string field_id = it.key();
                     auto f_it = fields.find(field_id);
                     if (f_it == fields.end()) {
                       mwt::http::set_error(res, 400, "bad_request",
                                            "Unknown field_id: " + field_id);
                       return;
                     }
                     const FieldDef &f = f_it->second;
                     auto err = validate_value(f, it.value());
                     if (err) {
                       mwt::http::set_error(res, 400, "bad_request",
                                            "Invalid value for field '" + f.name + "': " + *err);
                       return;
                     }

                     if (!it.value().is_null() && f.type == "image") {
                       if (it.value().is_string()) {
                         const std::string img_id = it.value().get<std::string>();
                         if (!can_access_image(db, *u, img_id)) {
                           mwt::http::set_error(res, 400, "bad_request",
                                                "Image not found: " + img_id);
                           return;
                         }
                       } else if (it.value().is_array()) {
                         for (const auto &v : it.value()) {
                           if (!v.is_string()) continue;
                           const std::string img_id = v.get<std::string>();
                           if (!can_access_image(db, *u, img_id)) {
                             mwt::http::set_error(res, 400, "bad_request",
                                                  "Image not found: " + img_id);
                             return;
                           }
                         }
                       }
                     }
                     if (!it.value().is_null() && f.type == "link") {
                       const std::string target_table = f.options.value("target_table_id", "");
                       if (target_table.empty()) {
                         mwt::http::set_error(res, 400, "bad_request",
                                              "Link field missing target_table_id");
                         return;
                       }
                       const bool multi = f.options.value("multi", false);
                       if (!multi) {
                         const std::string rid = it.value().get<std::string>();
                         if (!record_exists_in_table(db, target_table, rid)) {
                           mwt::http::set_error(res, 400, "bad_request",
                                                "Linked record not found: " + rid);
                           return;
                         }
                       } else {
                         for (const auto &rid_v : it.value()) {
                           const std::string rid = rid_v.get<std::string>();
                           if (!record_exists_in_table(db, target_table, rid)) {
                             mwt::http::set_error(res, 400, "bad_request",
                                                  "Linked record not found: " + rid);
                             return;
                           }
                         }
                       }
                     }
                   }

                   // Required field check: ensure after patch, required fields are not null.
                   for (const auto &kv : fields) {
                     const auto &f = kv.second;
                     if (!f.is_required) continue;
                     if (values.contains(f.id) && values[f.id].is_null()) {
                       mwt::http::set_error(res, 400, "bad_request",
                                            "Required field cannot be cleared: " + f.name);
                       return;
                     }
                   }

                   const auto now = mwt::util::unix_ms();
                   db.transaction([&](sqlite3 *conn) {
                     {
                       mwt::db::Statement st(conn, "UPDATE records SET updated_at = ? WHERE id = ?;");
                       st.bind_int64(1, now);
                       st.bind_text(2, record_id);
                       st.step();
                     }
                     {
                       mwt::db::Statement upsert(
                           conn,
                           "INSERT INTO record_values (record_id, field_id, value_json, updated_at) "
                           "VALUES (?, ?, ?, ?) "
                           "ON CONFLICT(record_id, field_id) DO UPDATE SET value_json=excluded.value_json, "
                           "updated_at=excluded.updated_at;");
                       mwt::db::Statement del(conn,
                                              "DELETE FROM record_values WHERE record_id = ? AND field_id = ?;");
                       for (auto it = values.begin(); it != values.end(); ++it) {
                         if (it.value().is_null()) {
                           del.bind_text(1, record_id);
                           del.bind_text(2, it.key());
                           del.step();
                           del.reset();
                           continue;
                         }
                         upsert.bind_text(1, record_id);
                         upsert.bind_text(2, it.key());
                         upsert.bind_text(3, it.value().dump());
                         upsert.bind_int64(4, now);
                         upsert.step();
                         upsert.reset();
                       }
                     }
                     return 0;
                   });

                   mwt::http::set_json(res, 200, {{"id", record_id}, {"updated_at", now}});
                 });

    server.Delete(R"(/api/v1/records/([0-9a-fA-F\-]+))",
                  [&](const httplib::Request &req, httplib::Response &res) {
                    auto u = require_user(db, req, res);
                    if (!u) return;
                    const std::string record_id = req.matches[1];
                    if (!can_access_record(db, *u, record_id)) {
                      mwt::http::set_error(res, 404, "not_found", "Record not found");
                      return;
                    }
                    auto changed = db.with_connection([&](sqlite3 *conn) {
                      mwt::db::Statement st(conn, "DELETE FROM records WHERE id = ?;");
                      st.bind_text(1, record_id);
                      st.step();
                      return sqlite3_changes(conn);
                    });
                    if (changed == 0) {
                      mwt::http::set_error(res, 404, "not_found", "Record not found");
                      return;
                    }
                    res.status = 204;
                  });

    // ---------------- Import ----------------
    // Imports records from CSV / Excel(.xls HTML table).
    //
    // - multipart/form-data with field name: file
    // - auto-detect by file extension, or force with ?format=csv|excel
    server.Post(R"(/api/v1/tables/([0-9a-fA-F\-]+)/import)",
                [&](const httplib::Request &req, httplib::Response &res) {
                  auto u = require_user(db, req, res);
                  if (!u) return;
                  const std::string table_id = req.matches[1];
                  if (!can_access_table(db, *u, table_id)) {
                    mwt::http::set_error(res, 404, "not_found", "Table not found");
                    return;
                  }

                  if (!req.is_multipart_form_data() || !req.has_file("file")) {
                    mwt::http::set_error(res, 400, "bad_request",
                                         "multipart/form-data with 'file' is required");
                    return;
                  }
                  auto file = req.get_file_value("file");
                  if (file.content.empty()) {
                    mwt::http::set_error(res, 400, "bad_request", "Empty file");
                    return;
                  }

                  const std::string cancel_token = req.get_header_value("X-MVT-Import-Token");
                  std::shared_ptr<std::atomic<bool>> cancel_flag;
                  struct TokenGuard {
                    ImportCancelRegistry *reg = nullptr;
                    std::string token;
                    ~TokenGuard() {
                      if (reg && !token.empty()) reg->unregister_token(token);
                    }
                  };
                  TokenGuard cancel_guard;
                  if (!cancel_token.empty() && cancel_token.size() <= 256) {
                    cancel_flag = std::make_shared<std::atomic<bool>>(false);
                    import_cancel.register_token(cancel_token, cancel_flag);
                    cancel_guard.reg = &import_cancel;
                    cancel_guard.token = cancel_token;
                  }
                  auto is_cancelled = [&]() -> bool { return cancel_flag && cancel_flag->load(); };

                  // By default, importing will extend enum choices when new values appear.
                  bool enum_extend = true;
                  if (req.has_param("enum_mode")) {
                    std::string m = req.get_param_value("enum_mode");
                    for (auto &c : m) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                    if (m == "strict") enum_extend = false;
                    if (m == "extend") enum_extend = true;
                  }

                  std::string format;
                  if (req.has_param("format")) format = req.get_param_value("format");
                  for (auto &c : format) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

                  auto lower_copy = [](std::string s) {
                    for (auto &c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                    return s;
                  };
                  std::string filename = lower_copy(file.filename);
                  if (format.empty()) {
                    if (filename.size() >= 4 && filename.ends_with(".csv")) format = "csv";
                    else if (filename.size() >= 4 && filename.ends_with(".xls")) format = "excel";
                    else if (filename.size() >= 5 && filename.ends_with(".xlsx")) format = "xlsx";
                    else if (filename.size() >= 4 && filename.ends_with(".zip")) format = "zip";
                    else if (lower_copy(file.content_type).find("text/csv") != std::string::npos) format = "csv";
                    else if (lower_copy(file.content_type).find("excel") != std::string::npos) format = "excel";
                    else if (lower_copy(file.content_type).find("zip") != std::string::npos) format = "zip";
                    else format = "csv";
                  }
                  if (format == "xls") format = "excel";
                  if (format != "csv" && format != "excel" && format != "xlsx" && format != "zip") {
                    mwt::http::set_error(res, 400, "bad_request", "format must be 'csv', 'excel', 'xlsx', or 'zip'");
                    return;
                  }

                  struct PendingImageImport {
                    std::string original_path;  // path inside zip (e.g. images/xxx.png)
                    std::string id;             // new image id in DB
                    std::string mime;
                    std::string storage_path;  // relative to data_dir
                    std::string bytes;
                  };

                  auto normalize_token = [](std::string s) {
                    for (auto &c : s) {
                      if (c == '\\') c = '/';
                    }
                    while (s.rfind("./", 0) == 0) s.erase(0, 2);
                    while (!s.empty() && s[0] == '/') s.erase(0, 1);
                    return s;
                  };

                  auto guess_image_mime = [](std::string_view bytes, std::string_view ext) -> std::string {
                    auto lower = [](std::string_view v) {
                      std::string s(v);
                      for (auto &c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                      return s;
                    };

                    // Magic number sniffing.
                    if (bytes.size() >= 8 &&
                        static_cast<unsigned char>(bytes[0]) == 0x89 && bytes[1] == 'P' && bytes[2] == 'N' &&
                        bytes[3] == 'G' && static_cast<unsigned char>(bytes[4]) == 0x0D &&
                        static_cast<unsigned char>(bytes[5]) == 0x0A &&
                        static_cast<unsigned char>(bytes[6]) == 0x1A &&
                        static_cast<unsigned char>(bytes[7]) == 0x0A) {
                      return "image/png";
                    }
                    if (bytes.size() >= 2 &&
                        static_cast<unsigned char>(bytes[0]) == 0xFF && static_cast<unsigned char>(bytes[1]) == 0xD8) {
                      return "image/jpeg";
                    }
                    if (bytes.size() >= 6 && bytes.substr(0, 3) == "GIF" &&
                        (bytes.substr(3, 3) == "87a" || bytes.substr(3, 3) == "89a")) {
                      return "image/gif";
                    }
                    if (bytes.size() >= 12 && bytes.substr(0, 4) == "RIFF" && bytes.substr(8, 4) == "WEBP") {
                      return "image/webp";
                    }
                    if (bytes.size() >= 2 && bytes[0] == 'B' && bytes[1] == 'M') {
                      return "image/bmp";
                    }

                    const std::string e = lower(ext);
                    if (e == "png") return "image/png";
                    if (e == "jpg" || e == "jpeg") return "image/jpeg";
                    if (e == "gif") return "image/gif";
                    if (e == "webp") return "image/webp";
                    if (e == "bmp") return "image/bmp";
                    if (e == "svg") return "image/svg+xml";
                    return "application/octet-stream";
                  };

	                  std::vector<PendingImageImport> pending_images;
	                  std::unordered_map<std::string, std::string> import_image_token_to_id;
	                  bool wps_embedded_images_loaded = false;

	                  auto try_load_wps_xlsx_cellimages = [&](std::string_view xlsx_bytes) -> bool {
	                    try {
	                      mwt::util::ZipReader xz(xlsx_bytes);
	                      if (!xz.has("xl/cellimages.xml") || !xz.has("xl/_rels/cellimages.xml.rels")) return false;

	                      const std::string rels_xml = xz.read_file("xl/_rels/cellimages.xml.rels");
	                      std::unordered_map<std::string, std::string> rid_to_target;
	                      rid_to_target.reserve(512);

	                      std::size_t rp = 0;
	                      while (rp < rels_xml.size()) {
	                        const std::size_t rel = rels_xml.find("<Relationship", rp);
	                        if (rel == std::string::npos) break;
	                        const std::size_t gt = rels_xml.find('>', rel);
	                        if (gt == std::string::npos) break;
	                        const std::string_view tag(rels_xml.data() + rel, gt - rel + 1);

	                        auto get_attr = [&](std::string_view name) -> std::string {
	                          const std::string key = std::string(name) + "=";
	                          const std::size_t pos = tag.find(key);
	                          if (pos == std::string_view::npos) return {};
	                          std::size_t q = pos + key.size();
	                          if (q >= tag.size()) return {};
	                          const char quote = tag[q];
	                          if (quote != '"' && quote != '\'') return {};
	                          const std::size_t end = tag.find(quote, q + 1);
	                          if (end == std::string_view::npos) return {};
	                          return std::string(tag.substr(q + 1, end - (q + 1)));
	                        };

	                        const std::string id = get_attr("Id");
	                        const std::string target = get_attr("Target");
	                        if (!id.empty() && !target.empty()) rid_to_target[id] = target;
	                        rp = gt + 1;
	                      }

	                      if (rid_to_target.empty()) return false;

	                      const std::string cell_xml = xz.read_file("xl/cellimages.xml");
	                      std::size_t pos = 0;
	                      int loaded = 0;
	                      while (pos < cell_xml.size()) {
	                        const std::size_t cnv = cell_xml.find("<xdr:cNvPr", pos);
	                        if (cnv == std::string::npos) break;
	                        const std::size_t gt = cell_xml.find('>', cnv);
	                        if (gt == std::string::npos) break;
	                        const std::string_view tag(cell_xml.data() + cnv, gt - cnv + 1);

	                        auto get_attr = [&](std::string_view name) -> std::string {
	                          const std::string key = std::string(name) + "=";
	                          const std::size_t p = tag.find(key);
	                          if (p == std::string_view::npos) return {};
	                          std::size_t q = p + key.size();
	                          if (q >= tag.size()) return {};
	                          const char quote = tag[q];
	                          if (quote != '"' && quote != '\'') return {};
	                          const std::size_t end = tag.find(quote, q + 1);
	                          if (end == std::string_view::npos) return {};
	                          return std::string(tag.substr(q + 1, end - (q + 1)));
	                        };

	                        const std::string name = get_attr("name");  // e.g. ID_XXXX...
	                        if (name.empty()) {
	                          pos = gt + 1;
	                          continue;
	                        }
	                        const std::size_t embed_pos = cell_xml.find("r:embed=\"", gt);
	                        if (embed_pos == std::string::npos) {
	                          pos = gt + 1;
	                          continue;
	                        }
	                        const std::size_t embed_start = embed_pos + std::string("r:embed=\"").size();
	                        const std::size_t embed_end = cell_xml.find('"', embed_start);
	                        if (embed_end == std::string::npos) {
	                          pos = gt + 1;
	                          continue;
	                        }
	                        const std::string rid = cell_xml.substr(embed_start, embed_end - embed_start);

	                        auto it = rid_to_target.find(rid);
	                        if (it == rid_to_target.end()) {
	                          pos = embed_end + 1;
	                          continue;
	                        }
	                        std::string target = it->second;
	                        // Relationship targets are relative to xl/
	                        if (target.rfind("xl/", 0) != 0) target = "xl/" + target;
	                        if (!xz.has(target)) {
	                          pos = embed_end + 1;
	                          continue;
	                        }
	                        const std::string img_bytes = xz.read_file(target);
	                        if (img_bytes.empty()) {
	                          pos = embed_end + 1;
	                          continue;
	                        }

	                        std::string ext = "bin";
	                        auto dot = target.find_last_of('.');
	                        if (dot != std::string::npos && dot + 1 < target.size()) {
	                          ext = target.substr(dot + 1);
	                          if (ext.size() > 8) ext = "bin";
	                        }

	                        PendingImageImport pi;
	                        pi.original_path = name;
	                        pi.id = mwt::util::uuid_v4();
	                        pi.mime = guess_image_mime(img_bytes, ext);
	                        pi.storage_path = (fs::path("images") / (pi.id + "." + ext)).string();
	                        pi.bytes = img_bytes;

	                        import_image_token_to_id[normalize_token(pi.original_path)] = pi.id;
	                        pending_images.push_back(std::move(pi));
	                        loaded += 1;

	                        pos = embed_end + 1;
	                      }

	                      return loaded > 0;
	                    } catch (...) {
	                      return false;
	                    }
	                  };

                  std::vector<std::vector<std::string>> rows;
                  std::string parsed_format = format;
                  try {
                    if (format == "zip") {
                      mwt::util::ZipReader zr(file.content);
                      const auto paths = zr.list_paths();

                      auto has = [&](std::string_view p) -> bool { return zr.get(p) != nullptr; };

                      std::string table_path;
                      if (has("table.csv")) table_path = "table.csv";
                      else if (has("table.xls")) table_path = "table.xls";
                      else if (has("table.xlsx")) table_path = "table.xlsx";
                      else {
                        std::vector<std::string> candidates;
                        for (const auto &p : paths) {
                          if (p.rfind("images/", 0) == 0) continue;
                          if (p.size() >= 4 && p.ends_with(".csv")) candidates.push_back(p);
                          else if (p.size() >= 4 && p.ends_with(".xls")) candidates.push_back(p);
                          else if (p.size() >= 5 && p.ends_with(".xlsx")) candidates.push_back(p);
                        }
                        if (candidates.size() == 1) table_path = candidates[0];
                        else if (candidates.empty())
                          throw std::runtime_error("zip package must contain table.csv / table.xls / table.xlsx");
                        else
                          throw std::runtime_error(
                              "zip package contains multiple tables; please keep only one (.csv/.xls/.xlsx)");
                      }

                      if (table_path.size() >= 4 && table_path.ends_with(".csv")) parsed_format = "csv";
                      else if (table_path.size() >= 4 && table_path.ends_with(".xls")) parsed_format = "excel";
                      else if (table_path.size() >= 5 && table_path.ends_with(".xlsx")) parsed_format = "xlsx";
                      else throw std::runtime_error("zip table file must be .csv/.xls/.xlsx");
                      const std::string table_bytes = zr.read_file(table_path);
	                      if (parsed_format == "csv") rows = mwt::util::parse_csv(table_bytes);
	                      else if (parsed_format == "excel") rows = mwt::util::parse_html_table(table_bytes);
	                      else rows = mwt::util::parse_xlsx(table_bytes);

	                      // WPS xlsx export: images are embedded in table.xlsx and referenced by DISPIMG("ID_...").
	                      if (parsed_format == "xlsx" && !rows.empty() && !rows[0].empty()) {
	                        bool maybe_has_images = false;
	                        for (const auto &h0 : rows[0]) {
	                          const std::string h = trim_copy(h0);
	                          if (h.rfind("图片", 0) == 0) {
	                            maybe_has_images = true;
	                            break;
	                          }
	                        }
	                        if (maybe_has_images) {
	                          wps_embedded_images_loaded = try_load_wps_xlsx_cellimages(table_bytes);
	                        }
	                      }

	                      // Load images from zip directories and pre-assign new ids.
	                      // (Skipped when WPS embedded images were successfully loaded to avoid duplicates and extra I/O.)
	                      if (!wps_embedded_images_loaded) {
	                        for (const auto &p0 : paths) {
	                          bool is_img = false;
	                          if (p0.rfind("images/", 0) == 0) is_img = true;
	                          if (p0.rfind("图片/", 0) == 0) is_img = true;
	                          if (!is_img) {
	                            const std::string needle = "/图片/";
	                            if (p0.find(needle) != std::string::npos) is_img = true;
	                          }
	                          if (!is_img) continue;
	                          if (!p0.empty() && p0.back() == '/') continue;  // directory entry
	                          const std::string img_bytes = zr.read_file(p0);
	                          if (img_bytes.empty()) continue;

	                          std::string ext = "bin";
	                          auto dot = p0.find_last_of('.');
	                          if (dot != std::string::npos && dot + 1 < p0.size()) {
	                            ext = p0.substr(dot + 1);
	                            if (ext.size() > 8) ext = "bin";
	                          }

	                          PendingImageImport pi;
	                          pi.original_path = p0;
	                          pi.id = mwt::util::uuid_v4();
	                          pi.mime = guess_image_mime(img_bytes, ext);
	                          pi.storage_path = (fs::path("images") / (pi.id + "." + ext)).string();
	                          pi.bytes = img_bytes;

	                          import_image_token_to_id[normalize_token(pi.original_path)] = pi.id;
	                          pending_images.push_back(std::move(pi));
	                        }
	                      }
	                    } else {
	                      if (format == "csv") rows = mwt::util::parse_csv(file.content);
	                      else if (format == "excel") rows = mwt::util::parse_html_table(file.content);
	                      else rows = mwt::util::parse_xlsx(file.content);
	                      if (format == "xlsx" && !rows.empty() && !rows[0].empty()) {
	                        bool maybe_has_images = false;
	                        for (const auto &h0 : rows[0]) {
	                          const std::string h = trim_copy(h0);
	                          if (h.rfind("图片", 0) == 0) {
	                            maybe_has_images = true;
	                            break;
	                          }
	                        }
	                        if (maybe_has_images) {
	                          wps_embedded_images_loaded = try_load_wps_xlsx_cellimages(file.content);
	                        }
	                      }
	                    }
	                  } catch (const std::exception &e) {
                    mwt::http::set_error(res, 400, "bad_request", std::string("Failed to parse file: ") + e.what());
                    return;
                  }
                  if (rows.empty() || rows[0].empty()) {
                    mwt::http::set_error(res, 400, "bad_request", "No rows found (need header row)");
                    return;
                  }

                  std::vector<fs::path> written_image_files;
                  if (!pending_images.empty()) {
                    for (const auto &pi : pending_images) {
                      if (is_cancelled()) {
                        for (const auto &p : written_image_files) {
                          std::error_code ec;
                          fs::remove(p, ec);
                        }
                        mwt::http::set_error(res, 409, "cancelled", "Import cancelled");
                        return;
                      }
                      fs::path abs = fs::path(cfg.data_dir) / pi.storage_path;
                      std::ofstream ofs(abs, std::ios::binary);
                      ofs.write(pi.bytes.data(), static_cast<std::streamsize>(pi.bytes.size()));
                      if (!ofs) {
                        for (const auto &p : written_image_files) {
                          std::error_code ec;
                          fs::remove(p, ec);
                        }
                        mwt::http::set_error(res, 500, "internal_error", "Failed to write imported image file");
                        return;
                      }
                      written_image_files.push_back(abs);
                    }
                  }

                  if (is_cancelled()) {
                    for (const auto &p : written_image_files) {
                      std::error_code ec;
                      fs::remove(p, ec);
                    }
                    mwt::http::set_error(res, 409, "cancelled", "Import cancelled");
                    return;
                  }

                  try {
                    const auto imported = db.transaction([&](sqlite3 *conn) -> int {
                      const auto now = mwt::util::unix_ms();

                      if (!pending_images.empty()) {
                        mwt::db::Statement st_ins(
                            conn,
                            "INSERT INTO images (id, owner_user_id, mime, size_bytes, storage_path, created_at) "
                            "VALUES (?, ?, ?, ?, ?, ?);");
                        for (const auto &pi : pending_images) {
                          if (is_cancelled()) throw std::runtime_error("import_cancelled");
                          st_ins.bind_text(1, pi.id);
                          st_ins.bind_text(2, u->id);
                          st_ins.bind_text(3, pi.mime);
                          st_ins.bind_int64(4, static_cast<int64_t>(pi.bytes.size()));
                          st_ins.bind_text(5, pi.storage_path);
                          st_ins.bind_int64(6, now);
                          st_ins.step();
                          st_ins.reset();
                        }
                      }

	                      // Load fields for table (by name).
	                      std::vector<FieldDef> fields;
	                      std::unordered_map<std::string, std::size_t> field_index_by_name;
	                      {
	                        mwt::db::Statement st(conn,
	                                              "SELECT id, table_id, name, type, is_required, options_json "
	                                              "FROM fields WHERE table_id = ? ORDER BY created_at ASC;");
	                        st.bind_text(1, table_id);
	                        while (st.step()) {
	                          json opts = json::parse(st.column_text(5), nullptr, false);
	                          if (opts.is_discarded()) opts = json::object();
	                          FieldDef f;
	                          f.id = st.column_text(0);
	                          f.table_id = st.column_text(1);
	                          f.name = st.column_text(2);
	                          f.type = st.column_text(3);
	                          f.is_required = st.column_int(4) != 0;
	                          f.options = opts;
	                          field_index_by_name[f.name] = fields.size();
	                          fields.push_back(std::move(f));
	                        }
	                      }

	                      // Auto-generate fields when the table is empty (no fields yet).
	                      if (fields.empty()) {
	                        const auto now0 = mwt::util::unix_ms();

	                        std::vector<std::string> header;
	                        header.reserve(rows[0].size());
	                        for (const auto &h : rows[0]) header.push_back(trim_copy(h));

	                        auto normalize_header = [&](const std::string &h) -> std::string {
	                          if (h.rfind("图片_", 0) == 0) return "图片";
	                          return h;
	                        };

	                        struct AutoField {
	                          std::string name;
	                          std::string type;
	                          json options = json::object();
	                          std::vector<std::size_t> src_cols;
	                        };

	                        std::vector<AutoField> auto_fields;
	                        std::unordered_map<std::string, std::size_t> by_name;

	                        for (std::size_t i = 0; i < header.size(); ++i) {
	                          const std::string h = normalize_header(header[i]);
	                          if (h.empty()) continue;
	                          auto it = by_name.find(h);
	                          if (it == by_name.end()) {
	                            AutoField af;
	                            af.name = h;
	                            af.src_cols.push_back(i);
	                            by_name[h] = auto_fields.size();
	                            auto_fields.push_back(std::move(af));
	                          } else {
	                            auto_fields[it->second].src_cols.push_back(i);
	                          }
	                        }

	                        auto contains_link_hint = [&](const std::string &h) -> bool {
	                          return h.find("关联") != std::string::npos;
	                        };

	                        auto contains_date_hint = [&](const std::string &h) -> bool {
	                          if (h.find("日期") != std::string::npos) return true;
	                          std::string low = h;
	                          for (auto &c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	                          return low.find("date") != std::string::npos;
	                        };

	                        auto contains_int_hint = [&](const std::string &h) -> bool {
	                          if (h.find("数量") != std::string::npos) return true;
	                          return false;
	                        };

	                        auto contains_float_hint = [&](const std::string &h) -> bool {
	                          if (h.find("价格") != std::string::npos) return true;
	                          if (h.find("金额") != std::string::npos) return true;
	                          return false;
	                        };

	                        auto infer_type_and_options = [&](AutoField &af) {
	                          if (af.name == "图片") {
	                            af.type = "image";
	                            af.options = json::object();
	                            return;
	                          }

	                          if (contains_link_hint(af.name)) {
	                            af.type = "string";
	                            af.options = json::object();
	                            return;
	                          }

	                          if (contains_date_hint(af.name)) {
	                            af.type = "date";
	                            af.options = json::object();
	                            return;
	                          }

	                          bool any = false;
	                          bool all_int = true;
	                          bool all_float = true;
	                          bool any_multi = false;

	                          std::vector<std::string> uniq;
	                          std::unordered_set<std::string> uniq_set;

	                          auto add_uniq = [&](const std::string &v) {
	                            if (v.empty()) return;
	                            if (uniq_set.insert(v).second) uniq.push_back(v);
	                          };

	                          auto can_int = [&](const std::string &s0) -> bool {
	                            const std::string s = trim_copy(s0);
	                            if (s.empty()) return false;
	                            std::size_t used = 0;
	                            try {
	                              std::stoll(s, &used, 10);
	                            } catch (...) {
	                              return false;
	                            }
	                            return used == s.size();
	                          };

	                          auto can_float = [&](const std::string &s0) -> bool {
	                            const std::string s = trim_copy(s0);
	                            if (s.empty()) return false;
	                            std::size_t used = 0;
	                            try {
	                              const double x = std::stod(s, &used);
	                              if (!std::isfinite(x)) return false;
	                            } catch (...) {
	                              return false;
	                            }
	                            return used == s.size();
	                          };

	                          const std::size_t max_rows = std::min<std::size_t>(rows.size(), 500);
	                          for (std::size_t r = 1; r < max_rows; ++r) {
	                            const auto &row = rows[r];
	                            for (const auto col_idx : af.src_cols) {
	                              if (col_idx >= row.size()) continue;
	                              const std::string cell = trim_copy(row[col_idx]);
	                              if (cell.empty()) continue;
	                              any = true;
	                              add_uniq(cell);

	                              if (split_list(cell).size() > 1) any_multi = true;
	                              if (!can_int(cell)) all_int = false;
	                              if (!can_float(cell)) all_float = false;
	                            }
	                          }

	                          if (!any) {
	                            af.type = "string";
	                            af.options = json::object();
	                            return;
	                          }

	                          if (contains_int_hint(af.name) && all_int) {
	                            af.type = "int";
	                            af.options = json::object();
	                            return;
	                          }
	                          if (contains_float_hint(af.name) && all_float) {
	                            af.type = "float";
	                            af.options = json::object();
	                            return;
	                          }

	                          if (all_int && uniq.size() > 60) {
	                            af.type = "int";
	                            af.options = json::object();
	                            return;
	                          }
	                          if (all_float && uniq.size() > 60) {
	                            af.type = "float";
	                            af.options = json::object();
	                            return;
	                          }

	                          // Enum inference: small-cardinality columns become enum.
	                          if (any_multi) {
	                            std::vector<std::string> choices;
	                            std::unordered_set<std::string> seen;
	                            for (std::size_t r = 1; r < max_rows; ++r) {
	                              const auto &row = rows[r];
	                              for (const auto col_idx : af.src_cols) {
	                                if (col_idx >= row.size()) continue;
	                                const std::string cell = trim_copy(row[col_idx]);
	                                if (cell.empty()) continue;
	                                for (const auto &p : split_list(cell)) {
	                                  if (p.empty()) continue;
	                                  if (seen.insert(p).second) choices.push_back(p);
	                                }
	                              }
	                            }
	                            if (!choices.empty() && choices.size() <= 200) {
	                              af.type = "enum_multi";
	                              af.options = json::object({{"choices", choices}});
	                              return;
	                            }
	                          } else {
	                            if (!uniq.empty() && uniq.size() <= 50) {
	                              af.type = "enum_single";
	                              af.options = json::object({{"choices", uniq}});
	                              return;
	                            }
	                          }

	                          af.type = "string";
	                          af.options = json::object();
	                        };

	                        for (auto &af : auto_fields) infer_type_and_options(af);

	                        // Ensure unique field names in this table.
	                        std::unordered_set<std::string> used_names;
	                        auto dedupe_name = [&](std::string base) -> std::string {
	                          if (base.empty()) base = "Field";
	                          std::string name = base;
	                          for (int n = 2; used_names.find(name) != used_names.end(); ++n) {
	                            name = base + "_" + std::to_string(n);
	                          }
	                          used_names.insert(name);
	                          return name;
	                        };

	                        mwt::db::Statement st_ins(
	                            conn,
	                            "INSERT INTO fields (id, table_id, name, type, is_required, options_json, created_at, "
	                            "updated_at) VALUES (?, ?, ?, ?, ?, ?, ?, ?);");
	                        int64_t ts = now0;
	                        for (std::size_t i = 0; i < auto_fields.size(); ++i) {
	                          AutoField &af = auto_fields[i];
	                          const std::string field_id = mwt::util::uuid_v4();
	                          const std::string fname = dedupe_name(af.name);
	                          const int64_t created_at = ts++;

	                          st_ins.bind_text(1, field_id);
	                          st_ins.bind_text(2, table_id);
	                          st_ins.bind_text(3, fname);
	                          st_ins.bind_text(4, af.type.empty() ? "string" : af.type);
	                          st_ins.bind_int(5, 0);
	                          st_ins.bind_text(6, af.options.dump());
	                          st_ins.bind_int64(7, created_at);
	                          st_ins.bind_int64(8, created_at);
	                          st_ins.step();
	                          st_ins.reset();
	                        }

	                        // Reload fields after auto-creation.
	                        fields.clear();
	                        field_index_by_name.clear();
	                        mwt::db::Statement st(conn,
	                                              "SELECT id, table_id, name, type, is_required, options_json "
	                                              "FROM fields WHERE table_id = ? ORDER BY created_at ASC;");
	                        st.bind_text(1, table_id);
	                        while (st.step()) {
	                          json opts = json::parse(st.column_text(5), nullptr, false);
	                          if (opts.is_discarded()) opts = json::object();
	                          FieldDef f;
	                          f.id = st.column_text(0);
	                          f.table_id = st.column_text(1);
	                          f.name = st.column_text(2);
	                          f.type = st.column_text(3);
	                          f.is_required = st.column_int(4) != 0;
	                          f.options = opts;
	                          field_index_by_name[f.name] = fields.size();
	                          fields.push_back(std::move(f));
	                        }
	                      }
	                      if (fields.empty()) throw std::runtime_error("Table has no fields");

                      struct Col {
                        std::size_t idx = 0;
                        FieldDef *field = nullptr;
                      };
	                      std::vector<Col> cols;
	                      cols.reserve(rows[0].size());
	                      for (std::size_t i = 0; i < rows[0].size(); ++i) {
	                        const std::string header = trim_copy(rows[0][i]);
	                        if (header.empty()) continue;
	                        std::string lookup = header;
	                        if (lookup.rfind("图片_", 0) == 0 && field_index_by_name.find("图片") != field_index_by_name.end()) {
	                          lookup = "图片";
	                        }
	                        auto it = field_index_by_name.find(lookup);
	                        if (it == field_index_by_name.end()) continue;
	                        cols.push_back(Col{i, &fields[it->second]});
	                      }

                      // Ensure required fields are present in the header.
                      for (const auto &f : fields) {
                        if (!f.is_required) continue;
                        bool present = false;
                        for (const auto &c : cols) {
                          if (c.field && c.field->id == f.id) {
                            present = true;
                            break;
                          }
                        }
                        if (!present) throw std::runtime_error("Missing required column in header: " + f.name);
                      }

                      std::unordered_map<std::string, std::unordered_set<std::string>> enum_choice_set;
                      std::unordered_set<std::string> enum_dirty;
                      if (enum_extend) {
                        for (auto &f : fields) {
                          if (f.type != "enum_single" && f.type != "enum_multi") continue;
                          if (!f.options.is_object()) f.options = json::object();
                          if (!f.options.contains("choices") || !f.options["choices"].is_array()) {
                            f.options["choices"] = json::array();
                          }
                          auto &set = enum_choice_set[f.id];
                          for (const auto &c : f.options["choices"]) {
                            if (c.is_string()) set.insert(c.get<std::string>());
                          }
                        }
                      }

                      mwt::db::Statement st_update_field(
                          conn, "UPDATE fields SET options_json = ?, updated_at = ? WHERE id = ?;");

                      auto ensure_enum_choice = [&](FieldDef &f, const std::string &v) {
                        if (!enum_extend) return;
                        if (v.empty()) return;
                        auto it = enum_choice_set.find(f.id);
                        if (it == enum_choice_set.end()) return;
                        if (it->second.insert(v).second) {
                          f.options["choices"].push_back(v);
                          enum_dirty.insert(f.id);
                        }
                      };

                      // Prepared statements for validation / inserts.
                      mwt::db::Statement st_img_owner(conn, "SELECT owner_user_id FROM images WHERE id = ? LIMIT 1;");
                      mwt::db::Statement st_img_by_path(
                          conn, "SELECT id, owner_user_id FROM images WHERE storage_path = ? LIMIT 1;");
                      mwt::db::Statement st_record_exists(
                          conn, "SELECT 1 FROM records WHERE id = ? AND table_id = ? LIMIT 1;");
                      mwt::db::Statement st_insert_record(
                          conn, "INSERT INTO records (id, table_id, created_at, updated_at) VALUES (?, ?, ?, ?);");
                      mwt::db::Statement st_insert_value(
                          conn,
                          "INSERT INTO record_values (record_id, field_id, value_json, updated_at) VALUES (?, ?, ?, ?);");

                      auto can_access_image_conn = [&](const std::string &image_id) -> bool {
                        st_img_owner.bind_text(1, image_id);
                        if (!st_img_owner.step()) {
                          st_img_owner.reset();
                          return false;
                        }
                        const std::string owner = st_img_owner.column_text(0);
                        st_img_owner.reset();
                        if (!owner.empty()) return owner == u->id;
                        return u->is_admin;
                      };

                      auto image_id_from_token = [&](const std::string &tok0) -> std::string {
                        const std::string tok = normalize_token(tok0);

                        if (!import_image_token_to_id.empty()) {
                          auto it = import_image_token_to_id.find(tok);
                          if (it != import_image_token_to_id.end()) return it->second;
                        }

                        if (tok.rfind("images/", 0) == 0 || tok.find('/') != std::string::npos) {
                          st_img_by_path.bind_text(1, tok);
                          if (!st_img_by_path.step()) {
                            st_img_by_path.reset();
                            throw std::runtime_error("Image not found by storage_path: " + tok);
                          }
                          const std::string id = st_img_by_path.column_text(0);
                          const std::string owner = st_img_by_path.column_text(1);
                          st_img_by_path.reset();
                          if (!owner.empty()) {
                            if (owner != u->id) throw std::runtime_error("No access to image: " + tok);
                          } else if (!u->is_admin) {
                            throw std::runtime_error("No access to image: " + tok);
                          }
                          return id;
                        }
                        if (!can_access_image_conn(tok)) throw std::runtime_error("Image not found: " + tok);
                        return tok;
                      };

                      auto merge_image_value = [&](json &dst, const json &src) {
                        auto push_unique = [&](const std::string &id) {
                          if (id.empty()) return;
                          if (dst.is_string()) {
                            if (dst.get<std::string>() == id) return;
                            const std::string first = dst.get<std::string>();
                            dst = json::array();
                            if (!first.empty()) dst.push_back(first);
                            dst.push_back(id);
                            return;
                          }
                          if (!dst.is_array()) {
                            dst = json::array();
                          }
                          for (const auto &x : dst) {
                            if (x.is_string() && x.get<std::string>() == id) return;
                          }
                          dst.push_back(id);
                        };

                        if (src.is_string()) {
                          push_unique(src.get<std::string>());
                        } else if (src.is_array()) {
                          for (const auto &x : src) {
                            if (!x.is_string()) continue;
                            push_unique(x.get<std::string>());
                          }
                        }

                        if (dst.is_array() && dst.size() == 1 && dst[0].is_string()) {
                          dst = dst[0].get<std::string>();
                        }
                      };

                      int imported = 0;

                      for (std::size_t r = 1; r < rows.size(); ++r) {
                        if (is_cancelled()) throw std::runtime_error("import_cancelled");
                        const auto &row = rows[r];
                        bool all_empty = true;
                        for (const auto &cell : row) {
                          if (!trim_copy(cell).empty()) {
                            all_empty = false;
                            break;
                          }
                        }
                        if (all_empty) continue;

                        json values = json::object();

                        for (const auto &c : cols) {
                          if (!c.field) continue;
                          if (c.idx >= row.size()) continue;
                          const std::string cell = trim_copy(row[c.idx]);
                          if (cell.empty()) continue;

                          FieldDef &f = *c.field;
                          json v;
                          if (f.type == "string") {
                            v = cell;
                          } else if (f.type == "int") {
                            std::size_t used = 0;
                            long long x = 0;
                            try {
                              x = std::stoll(cell, &used, 10);
                            } catch (...) {
                              throw std::runtime_error("Row " + std::to_string(r + 1) + " field '" + f.name +
                                                       "' expects int");
                            }
                            if (used != cell.size())
                              throw std::runtime_error("Row " + std::to_string(r + 1) + " field '" + f.name +
                                                       "' expects int");
                            v = x;
                          } else if (f.type == "float") {
                            std::size_t used = 0;
                            double x = 0;
                            try {
                              x = std::stod(cell, &used);
                            } catch (...) {
                              throw std::runtime_error("Row " + std::to_string(r + 1) + " field '" + f.name +
                                                       "' expects number");
                            }
                            if (used != cell.size())
                              throw std::runtime_error("Row " + std::to_string(r + 1) + " field '" + f.name +
                                                       "' expects number");
                            if (!std::isfinite(x))
                              throw std::runtime_error("Row " + std::to_string(r + 1) + " field '" + f.name +
                                                       "' expects finite number");
                            v = x;
                          } else if (f.type == "date") {
                            auto norm = normalize_date_cell(cell);
                            if (!norm) {
                              throw std::runtime_error("Row " + std::to_string(r + 1) + " field '" + f.name +
                                                       "' expects date");
                            }
                            v = *norm;
                          } else if (f.type == "enum_single") {
                            ensure_enum_choice(f, cell);
                            v = cell;
                          } else if (f.type == "enum_multi") {
                            json arr = json::array();
                            for (const auto &p : split_list(cell)) {
                              ensure_enum_choice(f, p);
                              arr.push_back(p);
                            }
                            v = arr;
                          } else if (f.type == "link") {
                            const bool multi = f.options.value("multi", false);
                            if (!multi) {
                              v = cell;
                            } else {
                              json arr = json::array();
                              for (const auto &p : split_list(cell)) arr.push_back(p);
                              v = arr;
                            }
                          } else if (f.type == "image") {
                            // For WPS exported xlsx, image cells contain formulas like:
                            //   =DISPIMG(&quot;ID_...&quot;,1)
                            // Note:
                            // - Comma is part of formula (",1)")
                            // - ';' appears inside html entities like "&quot;" so we must not treat it as a delimiter
                            //   for DISPIMG cells.
                            const bool looks_dispimg = (cell.find("DISPIMG") != std::string_view::npos ||
                                                       cell.find("dispimg") != std::string_view::npos);
                            std::vector<std::string> parts0;
                            if (looks_dispimg) {
                              auto id = mwt::util::extract_dispimg_id(cell);
                              if (!id) {
                                throw std::runtime_error("Row " + std::to_string(r + 1) + " field '" + f.name +
                                                         "' expects image id/path");
                              }
                              parts0.push_back(*id);
                            } else {
                              parts0 = split_list(cell);
                            }

                            std::vector<std::string> ids;
                            for (const auto &p0 : parts0) {
                              std::string tok = trim_copy(p0);
                              if (tok.empty()) continue;
                              if (auto id = mwt::util::extract_dispimg_id(tok)) tok = *id;
                              ids.push_back(image_id_from_token(tok));
                            }
                            if (ids.empty())
                              throw std::runtime_error("Row " + std::to_string(r + 1) + " field '" + f.name +
                                                       "' expects image id/path");
                            if (ids.size() == 1) {
                              v = ids[0];
                            } else {
                              json arr = json::array();
                              for (const auto &id : ids) arr.push_back(id);
                              v = arr;
                            }
                          } else {
                            throw std::runtime_error("Unsupported field type: " + f.type);
                          }

                          if (f.type == "image" && values.contains(f.id)) {
                            json merged = values[f.id];
                            merge_image_value(merged, v);
                            v = std::move(merged);
                          }

                          if (auto err = validate_value(f, v)) {
                            throw std::runtime_error("Row " + std::to_string(r + 1) + " field '" + f.name +
                                                     "': " + *err);
                          }

                          // Additional checks for link existence.
                          if (f.type == "link") {
                            const std::string target_table = f.options.value("target_table_id", "");
                            if (target_table.empty())
                              throw std::runtime_error("Link field missing target_table_id: " + f.name);
                            const bool multi = f.options.value("multi", false);
                            if (!multi) {
                              st_record_exists.bind_text(1, v.get<std::string>());
                              st_record_exists.bind_text(2, target_table);
                              const bool ok = st_record_exists.step();
                              st_record_exists.reset();
                              if (!ok)
                                throw std::runtime_error("Row " + std::to_string(r + 1) + " field '" + f.name +
                                                         "': linked record not found");
                            } else {
                              for (const auto &rid_v : v) {
                                const std::string rid = rid_v.get<std::string>();
                                st_record_exists.bind_text(1, rid);
                                st_record_exists.bind_text(2, target_table);
                                const bool ok = st_record_exists.step();
                                st_record_exists.reset();
                                if (!ok)
                                  throw std::runtime_error("Row " + std::to_string(r + 1) + " field '" + f.name +
                                                           "': linked record not found");
                              }
                            }
                          }

                          values[f.id] = v;
                        }

                        // Required fields must be present.
                        for (const auto &f : fields) {
                          if (!f.is_required) continue;
                          if (!values.contains(f.id)) {
                            throw std::runtime_error("Row " + std::to_string(r + 1) +
                                                     " missing required field: " + f.name);
                          }
                        }

                        const std::string record_id = mwt::util::uuid_v4();
                        st_insert_record.bind_text(1, record_id);
                        st_insert_record.bind_text(2, table_id);
                        st_insert_record.bind_int64(3, now);
                        st_insert_record.bind_int64(4, now);
                        st_insert_record.step();
                        st_insert_record.reset();

                        for (auto it = values.begin(); it != values.end(); ++it) {
                          st_insert_value.bind_text(1, record_id);
                          st_insert_value.bind_text(2, it.key());
                          st_insert_value.bind_text(3, it.value().dump());
                          st_insert_value.bind_int64(4, now);
                          st_insert_value.step();
                          st_insert_value.reset();
                        }

                        imported += 1;
                      }

                      if (enum_extend && !enum_dirty.empty()) {
                        for (auto &f : fields) {
                          if (enum_dirty.find(f.id) == enum_dirty.end()) continue;
                          st_update_field.bind_text(1, f.options.dump());
                          st_update_field.bind_int64(2, now);
                          st_update_field.bind_text(3, f.id);
                          st_update_field.step();
                          st_update_field.reset();
                        }
                      }

                      return imported;
                    });

                    mwt::http::set_json(res, 200, {{"imported", imported}});
                  } catch (const std::exception &e) {
                    for (const auto &p : written_image_files) {
                      std::error_code ec;
                      fs::remove(p, ec);
                    }
                    if (std::string(e.what()) == "import_cancelled" || is_cancelled()) {
                      mwt::http::set_error(res, 409, "cancelled", "Import cancelled");
                    } else {
                      mwt::http::set_error(res, 400, "bad_request", e.what());
                    }
                    return;
                  }
                });

    // ---------------- Export ----------------
    // Returns a zip package containing:
    // - table.csv (or table.xls for format=excel) with image fields using relative paths
    // - images/<id>.<ext> files referenced by the exported records
    server.Get(R"(/api/v1/tables/([0-9a-fA-F\-]+)/export)",
               [&](const httplib::Request &req, httplib::Response &res) {
                 auto u = require_user(db, req, res);
                 if (!u) return;
                 const std::string table_id = req.matches[1];
                 if (!can_access_table(db, *u, table_id)) {
                   mwt::http::set_error(res, 404, "not_found", "Table not found");
                   return;
                 }

                 std::string format = "csv";
                 if (req.has_param("format")) format = req.get_param_value("format");
                 for (auto &c : format) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                 if (format == "xlsx" || format == "xls") format = "excel";
                 if (format != "csv" && format != "excel") {
                   mwt::http::set_error(res, 400, "bad_request", "format must be 'csv' or 'excel'");
                   return;
                 }

                 std::string table_name = "table";
                 std::vector<FieldDef> fields;
                 struct ExportRecord {
                   std::string id;
                   int64_t created_at = 0;
                   int64_t updated_at = 0;
                   json values = json::object();
                 };
                 std::vector<ExportRecord> records;

                 db.with_connection([&](sqlite3 *conn) {
                   {
                     mwt::db::Statement st(conn, "SELECT name FROM tables WHERE id = ? LIMIT 1;");
                     st.bind_text(1, table_id);
                     if (st.step()) table_name = st.column_text(0);
                   }

                   {
                     mwt::db::Statement st(conn,
                                           "SELECT id, name, type, is_required, options_json "
                                           "FROM fields WHERE table_id = ? ORDER BY created_at ASC;");
                     st.bind_text(1, table_id);
                     while (st.step()) {
                       json opts = json::parse(st.column_text(4), nullptr, false);
                       if (opts.is_discarded()) opts = json::object();
                       FieldDef f;
                       f.id = st.column_text(0);
                       f.table_id = table_id;
                       f.name = st.column_text(1);
                       f.type = st.column_text(2);
                       f.is_required = st.column_int(3) != 0;
                       f.options = opts;
                       fields.push_back(std::move(f));
                     }
                   }

                   {
                     std::unordered_map<std::string, std::size_t> index;
                     mwt::db::Statement st(
                         conn,
                         "SELECT r.id, r.created_at, r.updated_at, rv.field_id, rv.value_json "
                         "FROM records r LEFT JOIN record_values rv ON rv.record_id = r.id "
                         "WHERE r.table_id = ? "
                         "ORDER BY r.created_at ASC;");
                     st.bind_text(1, table_id);
                     while (st.step()) {
                       const std::string rid = st.column_text(0);
                       auto it = index.find(rid);
                       if (it == index.end()) {
                         ExportRecord rec;
                         rec.id = rid;
                         rec.created_at = st.column_int64(1);
                         rec.updated_at = st.column_int64(2);
                         records.push_back(std::move(rec));
                         index[rid] = records.size() - 1;
                         it = index.find(rid);
                       }
                       const std::string field_id = st.column_text(3);
                       if (!field_id.empty()) {
                         json v = json::parse(st.column_text(4), nullptr, false);
                         if (v.is_discarded()) v = nullptr;
                         records[it->second].values[field_id] = v;
                       }
                     }
                   }
                   return 0;
                 });

                 // Collect image ids referenced in records.
                 std::unordered_set<std::string> image_ids;
                 for (const auto &f : fields) {
                   if (f.type != "image") continue;
                   for (const auto &r : records) {
                     if (!r.values.contains(f.id)) continue;
                     const json &v = r.values[f.id];
                     if (v.is_string()) {
                       const std::string id = v.get<std::string>();
                       if (!id.empty()) image_ids.insert(id);
                     } else if (v.is_array()) {
                       for (const auto &x : v) {
                         if (!x.is_string()) continue;
                         const std::string id = x.get<std::string>();
                         if (!id.empty()) image_ids.insert(id);
                       }
                     }
                   }
                 }

                 // Resolve image_id -> storage_path for this user and read file bytes.
                 std::unordered_map<std::string, std::string> image_path;
                 std::vector<std::string> missing;
                 if (!image_ids.empty()) {
                   db.with_connection([&](sqlite3 *conn) {
                     const char *sql =
                         u->is_admin
                             ? "SELECT storage_path FROM images WHERE id = ? AND "
                               "(owner_user_id = ? OR owner_user_id IS NULL OR owner_user_id = '') LIMIT 1;"
                             : "SELECT storage_path FROM images WHERE id = ? AND owner_user_id = ? LIMIT 1;";
                     mwt::db::Statement st(conn, sql);
                     for (const auto &id : image_ids) {
                       st.bind_text(1, id);
                       st.bind_text(2, u->id);
                       if (st.step()) {
                         image_path[id] = st.column_text(0);
                       } else {
                         missing.push_back("missing_db: " + id);
                       }
                       st.reset();
                     }
                     return 0;
                   });
                 }

                 auto format_cell = [&](const FieldDef &f, const json *vp) -> std::string {
                   if (!vp || vp->is_null()) return "";
                   const json &v = *vp;
                   if (f.type == "image") {
                     std::vector<std::string> parts;
                     if (v.is_string()) {
                       const std::string id = v.get<std::string>();
                       if (!id.empty()) {
                         auto it = image_path.find(id);
                         parts.push_back(it != image_path.end() ? it->second : id);
                       }
                     } else if (v.is_array()) {
                       for (const auto &x : v) {
                         if (!x.is_string()) continue;
                         const std::string id = x.get<std::string>();
                         if (id.empty()) continue;
                         auto it = image_path.find(id);
                         parts.push_back(it != image_path.end() ? it->second : id);
                       }
                     } else {
                       return v.dump();
                     }
                     std::string out;
                     for (std::size_t i = 0; i < parts.size(); ++i) {
                       if (i) out.push_back(';');
                       out.append(parts[i]);
                     }
                     return out;
                   }
                   if (f.type == "enum_multi" || (f.type == "link" && f.options.value("multi", false))) {
                     if (!v.is_array()) return v.dump();
                     std::string out;
                     for (std::size_t i = 0; i < v.size(); ++i) {
                       if (i) out.push_back(';');
                       if (v[i].is_string()) {
                         out.append(v[i].get<std::string>());
                       } else {
                         out.append(v[i].dump());
                       }
                     }
                     return out;
                   }
                   if (v.is_string()) return v.get<std::string>();
                   if (v.is_number() || v.is_boolean()) return v.dump();
                   if (v.is_array() || v.is_object()) return v.dump();
                   return "";
                 };

                 std::string main_file;
                 std::string main_name;

                 if (format == "csv") {
                   main_name = "table.csv";
                   main_file = "\xEF\xBB\xBF";  // UTF-8 BOM for Excel compatibility
                   // header
                   for (std::size_t i = 0; i < fields.size(); ++i) {
                     if (i) main_file.push_back(',');
                     main_file.append(csv_escape(fields[i].name));
                   }
                   main_file.append("\r\n");
                   // rows
                   for (const auto &r : records) {
                     for (std::size_t i = 0; i < fields.size(); ++i) {
                       if (i) main_file.push_back(',');
                       const auto &f = fields[i];
                       if (r.values.contains(f.id)) {
                         const std::string cell = format_cell(f, &r.values[f.id]);
                         main_file.append(csv_escape(cell));
                       } else {
                         // empty
                       }
                     }
                     main_file.append("\r\n");
                   }
                 } else {
                   main_name = "table.xls";
                   main_file.reserve(1024);
                   main_file.append("<html><head><meta charset=\"utf-8\" /></head><body>");
                   main_file.append("<h3>");
                   main_file.append(html_escape(table_name));
                   main_file.append("</h3>");
                   main_file.append("<table border=\"1\" cellspacing=\"0\" cellpadding=\"4\">");
                   main_file.append("<tr>");
                   for (const auto &f : fields) {
                     main_file.append("<th>");
                     main_file.append(html_escape(f.name));
                     main_file.append("</th>");
                   }
                   main_file.append("</tr>");
                   for (const auto &r : records) {
                     main_file.append("<tr>");
                     for (const auto &f : fields) {
                       std::string cell;
                       if (r.values.contains(f.id)) cell = format_cell(f, &r.values[f.id]);
                       main_file.append("<td>");
                       main_file.append(html_escape(cell));
                       main_file.append("</td>");
                     }
                     main_file.append("</tr>");
                   }
                   main_file.append("</table></body></html>");
                 }

                 mwt::util::ZipBuilder zb;
                 zb.add_file(main_name, std::move(main_file));

                 // Add image binaries into zip using storage_path as relative path.
                 for (const auto &kv : image_path) {
                   const std::string &storage = kv.second;
                   if (storage.empty()) {
                     missing.push_back("missing_storage_path: " + kv.first);
                     continue;
                   }
                   fs::path abs = fs::path(cfg.data_dir) / storage;
                   std::ifstream ifs(abs, std::ios::binary);
                   if (!ifs) {
                     missing.push_back("missing_file: " + kv.first + " -> " + storage);
                     continue;
                   }
                   std::string content((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
                   zb.add_file(storage, std::move(content));
                 }

                 if (!missing.empty()) {
                   std::string txt;
                   for (const auto &line : missing) {
                     txt.append(line);
                     txt.push_back('\n');
                   }
                   zb.add_file("missing_images.txt", std::move(txt));
                 }

                 const std::string zip = zb.finish();
                 const std::string zip_name =
                     "mvt_export_" + table_id.substr(0, 8) + "_" + format + ".zip";
                 res.set_header("Content-Disposition", "attachment; filename=\"" + zip_name + "\"");
                 res.set_header("Cache-Control", "no-store");
                 res.status = 200;
                 res.set_content(zip, "application/zip");
               });

    // ---------------- Images ----------------
    server.Post("/api/v1/images", [&](const httplib::Request &req, httplib::Response &res) {
      auto u = require_user(db, req, res);
      if (!u) return;
      if (!req.is_multipart_form_data() || !req.has_file("file")) {
        mwt::http::set_error(res, 400, "bad_request", "multipart/form-data with 'file' is required");
        return;
      }
      auto file = req.get_file_value("file");
      if (file.content.empty()) {
        mwt::http::set_error(res, 400, "bad_request", "Empty file");
        return;
      }
      if (file.content_type.rfind("image/", 0) != 0) {
        mwt::http::set_error(res, 400, "bad_request", "Only image/* is allowed");
        return;
      }

      const auto id = mwt::util::uuid_v4();
      const auto now = mwt::util::unix_ms();
      const auto size_bytes = static_cast<int64_t>(file.content.size());

      std::string ext = "bin";
      auto dot = file.filename.find_last_of('.');
      if (dot != std::string::npos && dot + 1 < file.filename.size()) {
        ext = file.filename.substr(dot + 1);
        if (ext.size() > 8) ext = "bin";
      }

      fs::path rel = fs::path("images") / (id + "." + ext);
      fs::path abs = fs::path(cfg.data_dir) / rel;

      {
        std::ofstream ofs(abs, std::ios::binary);
        ofs.write(file.content.data(), static_cast<std::streamsize>(file.content.size()));
        if (!ofs) {
          mwt::http::set_error(res, 500, "internal_error", "Failed to write file");
          return;
        }
      }

      db.with_connection([&](sqlite3 *conn) {
        mwt::db::Statement st(
            conn,
            "INSERT INTO images (id, owner_user_id, mime, size_bytes, storage_path, created_at) "
            "VALUES (?, ?, ?, ?, ?, ?);");
        st.bind_text(1, id);
        st.bind_text(2, u->id);
        st.bind_text(3, file.content_type);
        st.bind_int64(4, size_bytes);
        st.bind_text(5, rel.string());
        st.bind_int64(6, now);
        st.step();
        return 0;
      });

      mwt::http::set_json(res, 201,
                          {{"id", id},
                           {"mime", file.content_type},
                           {"size_bytes", size_bytes},
                           {"url", "/api/v1/images/" + id}});
    });

    server.Get(R"(/api/v1/images/([0-9a-fA-F\-]+)/meta)",
               [&](const httplib::Request &req, httplib::Response &res) {
                 auto u = require_user(db, req, res);
                 if (!u) return;
                 const std::string image_id = req.matches[1];
                 auto meta = db.with_connection([&](sqlite3 *conn) -> std::optional<json> {
                   const char *sql =
                       u->is_admin
                           ? "SELECT id, mime, size_bytes, storage_path, created_at FROM images WHERE id = ? AND "
                             "(owner_user_id = ? OR owner_user_id IS NULL OR owner_user_id = '') LIMIT 1;"
                           : "SELECT id, mime, size_bytes, storage_path, created_at FROM images WHERE id = ? AND "
                             "owner_user_id = ? LIMIT 1;";
                   mwt::db::Statement st(conn, sql);
                   st.bind_text(1, image_id);
                   st.bind_text(2, u->id);
                   if (!st.step()) return std::nullopt;
                   return json{{"id", st.column_text(0)},
                               {"mime", st.column_text(1)},
                               {"size_bytes", st.column_int64(2)},
                               {"storage_path", st.column_text(3)},
                               {"created_at", st.column_int64(4)},
                               {"url", "/api/v1/images/" + st.column_text(0)}};
                 });
                 if (!meta) {
                   mwt::http::set_error(res, 404, "not_found", "Image not found");
                   return;
                 }
                 mwt::http::set_json(res, 200, *meta);
               });

    server.Get(R"(/api/v1/images/([0-9a-fA-F\-]+))",
               [&](const httplib::Request &req, httplib::Response &res) {
                 auto u = require_user(db, req, res);
                 if (!u) return;
                 const std::string image_id = req.matches[1];
                 auto row = db.with_connection([&](sqlite3 *conn) -> std::optional<std::pair<std::string, std::string>> {
                   const char *sql =
                       u->is_admin
                           ? "SELECT mime, storage_path FROM images WHERE id = ? AND "
                             "(owner_user_id = ? OR owner_user_id IS NULL OR owner_user_id = '') LIMIT 1;"
                           : "SELECT mime, storage_path FROM images WHERE id = ? AND owner_user_id = ? LIMIT 1;";
                   mwt::db::Statement st(conn, sql);
                   st.bind_text(1, image_id);
                   st.bind_text(2, u->id);
                   if (!st.step()) return std::nullopt;
                   return std::make_pair(st.column_text(0), st.column_text(1));
                 });
                 if (!row) {
                   mwt::http::set_error(res, 404, "not_found", "Image not found");
                   return;
                 }
                 const auto &mime = row->first;
                 fs::path abs = fs::path(cfg.data_dir) / row->second;

                 std::ifstream ifs(abs, std::ios::binary);
                 if (!ifs) {
                   mwt::http::set_error(res, 500, "internal_error", "Image file missing on disk");
                   return;
                 }
                 std::string content((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
                 res.status = 200;
                 res.set_content(std::move(content), mime);
               });

    std::cout << "MVT server listening on http://" << cfg.bind_host << ":" << cfg.port << std::endl;
    if (!server.listen(cfg.bind_host, cfg.port)) {
      std::cerr << "Failed to listen on " << cfg.bind_host << ":" << cfg.port << "\n";
      return 1;
    }
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "Fatal: " << e.what() << "\n";
    return 1;
  }
}
