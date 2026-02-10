#pragma once

#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>

struct sqlite3;
struct sqlite3_stmt;

namespace mwt::db {

class Statement {
public:
  Statement(sqlite3 *db, std::string_view sql);
  ~Statement();

  Statement(const Statement &) = delete;
  Statement &operator=(const Statement &) = delete;
  Statement(Statement &&other) noexcept;
  Statement &operator=(Statement &&other) noexcept;

  void bind_text(int idx, std::string_view v);
  void bind_int64(int idx, int64_t v);
  void bind_int(int idx, int v);
  void bind_null(int idx);

  // Returns true when a row is available (SQLITE_ROW), false on done (SQLITE_DONE).
  bool step();

  void reset();

  int column_count() const;
  std::string column_name(int idx) const;
  std::string column_text(int idx) const;
  int64_t column_int64(int idx) const;
  int column_int(int idx) const;

private:
  sqlite3 *db_ = nullptr;
  sqlite3_stmt *stmt_ = nullptr;
};

class Database {
public:
  explicit Database(const std::string &path);
  ~Database();

  Database(const Database &) = delete;
  Database &operator=(const Database &) = delete;

  void exec(const std::string &sql);

  template <class Fn>
  auto with_connection(Fn &&fn) -> decltype(fn(static_cast<sqlite3 *>(nullptr))) {
    std::lock_guard<std::mutex> lock(mtx_);
    return fn(db_);
  }

  template <class Fn>
  auto transaction(Fn &&fn) -> decltype(fn(static_cast<sqlite3 *>(nullptr))) {
    std::lock_guard<std::mutex> lock(mtx_);
    exec_unlocked("BEGIN IMMEDIATE;");
    try {
      auto out = fn(db_);
      exec_unlocked("COMMIT;");
      return out;
    } catch (...) {
      try {
        exec_unlocked("ROLLBACK;");
      } catch (...) {
      }
      throw;
    }
  }

private:
  void exec_unlocked(const std::string &sql);

  sqlite3 *db_ = nullptr;
  std::mutex mtx_;
};

}  // namespace mwt::db
