#include "db/database.h"

#include <sqlite3.h>

#include <stdexcept>
#include <utility>

namespace mwt::db {

[[noreturn]] static void throw_sqlite(sqlite3 *db, const std::string &ctx) {
  const char *msg = sqlite3_errmsg(db);
  throw std::runtime_error(ctx + ": " + (msg ? msg : "sqlite error"));
}

Statement::Statement(sqlite3 *db, std::string_view sql) : db_(db) {
  int rc = sqlite3_prepare_v2(db_, sql.data(), static_cast<int>(sql.size()), &stmt_, nullptr);
  if (rc != SQLITE_OK) throw_sqlite(db_, "prepare");
}

Statement::~Statement() {
  if (stmt_) sqlite3_finalize(stmt_);
}

Statement::Statement(Statement &&other) noexcept {
  db_ = other.db_;
  stmt_ = other.stmt_;
  other.db_ = nullptr;
  other.stmt_ = nullptr;
}

Statement &Statement::operator=(Statement &&other) noexcept {
  if (this == &other) return *this;
  if (stmt_) sqlite3_finalize(stmt_);
  db_ = other.db_;
  stmt_ = other.stmt_;
  other.db_ = nullptr;
  other.stmt_ = nullptr;
  return *this;
}

void Statement::bind_text(int idx, std::string_view v) {
  int rc = sqlite3_bind_text(stmt_, idx, v.data(), static_cast<int>(v.size()), SQLITE_TRANSIENT);
  if (rc != SQLITE_OK) throw_sqlite(db_, "bind_text");
}

void Statement::bind_int64(int idx, int64_t v) {
  int rc = sqlite3_bind_int64(stmt_, idx, static_cast<sqlite3_int64>(v));
  if (rc != SQLITE_OK) throw_sqlite(db_, "bind_int64");
}

void Statement::bind_int(int idx, int v) {
  int rc = sqlite3_bind_int(stmt_, idx, v);
  if (rc != SQLITE_OK) throw_sqlite(db_, "bind_int");
}

void Statement::bind_null(int idx) {
  int rc = sqlite3_bind_null(stmt_, idx);
  if (rc != SQLITE_OK) throw_sqlite(db_, "bind_null");
}

bool Statement::step() {
  int rc = sqlite3_step(stmt_);
  if (rc == SQLITE_ROW) return true;
  if (rc == SQLITE_DONE) return false;
  throw_sqlite(db_, "step");
}

void Statement::reset() {
  int rc = sqlite3_reset(stmt_);
  if (rc != SQLITE_OK) throw_sqlite(db_, "reset");
  rc = sqlite3_clear_bindings(stmt_);
  if (rc != SQLITE_OK) throw_sqlite(db_, "clear_bindings");
}

int Statement::column_count() const { return sqlite3_column_count(stmt_); }

std::string Statement::column_name(int idx) const {
  const char *name = sqlite3_column_name(stmt_, idx);
  return name ? std::string(name) : std::string();
}

std::string Statement::column_text(int idx) const {
  const unsigned char *txt = sqlite3_column_text(stmt_, idx);
  if (!txt) return {};
  return std::string(reinterpret_cast<const char *>(txt));
}

int64_t Statement::column_int64(int idx) const {
  return static_cast<int64_t>(sqlite3_column_int64(stmt_, idx));
}

int Statement::column_int(int idx) const { return sqlite3_column_int(stmt_, idx); }

Database::Database(const std::string &path) {
  int rc = sqlite3_open_v2(path.c_str(), &db_, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr);
  if (rc != SQLITE_OK) throw_sqlite(db_, "open");

  exec_unlocked("PRAGMA foreign_keys=ON;");
  exec_unlocked("PRAGMA busy_timeout=5000;");
}

Database::~Database() {
  if (db_) sqlite3_close(db_);
}

void Database::exec_unlocked(const std::string &sql) {
  char *errmsg = nullptr;
  int rc = sqlite3_exec(db_, sql.c_str(), nullptr, nullptr, &errmsg);
  if (rc != SQLITE_OK) {
    std::string msg = errmsg ? std::string(errmsg) : std::string("sqlite exec error");
    if (errmsg) sqlite3_free(errmsg);
    throw std::runtime_error("exec: " + msg);
  }
}

void Database::exec(const std::string &sql) {
  std::lock_guard<std::mutex> lock(mtx_);
  exec_unlocked(sql);
}

}  // namespace mwt::db
