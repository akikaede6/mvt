#include "db/migrations.h"

#include "db/database.h"

#include <sqlite3.h>

#include <string>

namespace mwt::db {
namespace {

bool column_exists(Database &db, const std::string &table, const std::string &column) {
  return db.with_connection([&](sqlite3 *conn) {
    Statement st(conn, "PRAGMA table_info(" + table + ");");
    while (st.step()) {
      if (st.column_text(1) == column) return true;
    }
    return false;
  });
}

}  // namespace

void apply_migrations(Database &db) {
  db.exec(R"SQL(
CREATE TABLE IF NOT EXISTS documents (
  id TEXT PRIMARY KEY,
  owner_user_id TEXT,
  name TEXT NOT NULL,
  created_at INTEGER NOT NULL,
  updated_at INTEGER NOT NULL
);

CREATE TABLE IF NOT EXISTS tables (
  id TEXT PRIMARY KEY,
  document_id TEXT NOT NULL,
  name TEXT NOT NULL,
  created_at INTEGER NOT NULL,
  updated_at INTEGER NOT NULL,
  FOREIGN KEY(document_id) REFERENCES documents(id) ON DELETE CASCADE
);

CREATE TABLE IF NOT EXISTS fields (
  id TEXT PRIMARY KEY,
  table_id TEXT NOT NULL,
  name TEXT NOT NULL,
  type TEXT NOT NULL,
  is_required INTEGER NOT NULL DEFAULT 0,
  options_json TEXT NOT NULL DEFAULT '{}',
  created_at INTEGER NOT NULL,
  updated_at INTEGER NOT NULL,
  FOREIGN KEY(table_id) REFERENCES tables(id) ON DELETE CASCADE,
  UNIQUE(table_id, name)
);

CREATE TABLE IF NOT EXISTS records (
  id TEXT PRIMARY KEY,
  table_id TEXT NOT NULL,
  created_at INTEGER NOT NULL,
  updated_at INTEGER NOT NULL,
  FOREIGN KEY(table_id) REFERENCES tables(id) ON DELETE CASCADE
);

CREATE TABLE IF NOT EXISTS record_values (
  record_id TEXT NOT NULL,
  field_id TEXT NOT NULL,
  value_json TEXT NOT NULL,
  updated_at INTEGER NOT NULL,
  PRIMARY KEY(record_id, field_id),
  FOREIGN KEY(record_id) REFERENCES records(id) ON DELETE CASCADE,
  FOREIGN KEY(field_id) REFERENCES fields(id) ON DELETE CASCADE
);

CREATE TABLE IF NOT EXISTS images (
  id TEXT PRIMARY KEY,
  owner_user_id TEXT,
  mime TEXT NOT NULL,
  size_bytes INTEGER NOT NULL,
  storage_path TEXT NOT NULL,
  created_at INTEGER NOT NULL
);

CREATE TABLE IF NOT EXISTS users (
  id TEXT PRIMARY KEY,
  username TEXT NOT NULL UNIQUE,
  display_name TEXT NOT NULL DEFAULT '',
  password_hash TEXT NOT NULL DEFAULT '',
  is_admin INTEGER NOT NULL DEFAULT 0,
  api_token TEXT NOT NULL DEFAULT '',
  created_at INTEGER NOT NULL,
  updated_at INTEGER NOT NULL
);

CREATE TABLE IF NOT EXISTS sessions (
  id TEXT PRIMARY KEY,
  user_id TEXT NOT NULL,
  token TEXT NOT NULL UNIQUE,
  created_at INTEGER NOT NULL,
  expires_at INTEGER NOT NULL,
  FOREIGN KEY(user_id) REFERENCES users(id) ON DELETE CASCADE
);
)SQL");

  // Incremental upgrades for existing databases.
  if (!column_exists(db, "documents", "owner_user_id")) {
    db.exec("ALTER TABLE documents ADD COLUMN owner_user_id TEXT;");
  }
  if (!column_exists(db, "images", "owner_user_id")) {
    db.exec("ALTER TABLE images ADD COLUMN owner_user_id TEXT;");
  }
  if (!column_exists(db, "users", "password_hash")) {
    db.exec("ALTER TABLE users ADD COLUMN password_hash TEXT NOT NULL DEFAULT '';");
  }
  if (!column_exists(db, "users", "is_admin")) {
    db.exec("ALTER TABLE users ADD COLUMN is_admin INTEGER NOT NULL DEFAULT 0;");
  }
}

}  // namespace mwt::db
