#include <gtest/gtest.h>

#include <sqlite3.h>

#include <string>

#include "db/database.h"
#include "db/migrations.h"
#include "util/time.h"
#include "util/uuid.h"

namespace {

int64_t count_rows(mwt::db::Database &db, const std::string &sql) {
  return db.with_connection([&](sqlite3 *conn) {
    mwt::db::Statement st(conn, sql);
    if (!st.step()) return int64_t{0};
    return st.column_int64(0);
  });
}

bool has_column(mwt::db::Database &db, const std::string &table, const std::string &column) {
  return db.with_connection([&](sqlite3 *conn) {
    mwt::db::Statement st(conn, "PRAGMA table_info(" + table + ");");
    while (st.step()) {
      if (st.column_text(1) == column) return true;
    }
    return false;
  });
}

}  // namespace

TEST(sqlite_migrations, create_tables) {
  mwt::db::Database db(":memory:");
  mwt::db::apply_migrations(db);

  EXPECT_GE(count_rows(db, "SELECT COUNT(*) FROM sqlite_master WHERE type='table';"), 1);
  EXPECT_EQ(count_rows(db, "SELECT COUNT(*) FROM sqlite_master WHERE name='documents';"), 1);
  EXPECT_EQ(count_rows(db, "SELECT COUNT(*) FROM sqlite_master WHERE name='tables';"), 1);
  EXPECT_EQ(count_rows(db, "SELECT COUNT(*) FROM sqlite_master WHERE name='fields';"), 1);
  EXPECT_EQ(count_rows(db, "SELECT COUNT(*) FROM sqlite_master WHERE name='records';"), 1);
  EXPECT_EQ(count_rows(db, "SELECT COUNT(*) FROM sqlite_master WHERE name='record_values';"), 1);
  EXPECT_EQ(count_rows(db, "SELECT COUNT(*) FROM sqlite_master WHERE name='images';"), 1);
  EXPECT_EQ(count_rows(db, "SELECT COUNT(*) FROM sqlite_master WHERE name='users';"), 1);
  EXPECT_EQ(count_rows(db, "SELECT COUNT(*) FROM sqlite_master WHERE name='sessions';"), 1);

  EXPECT_TRUE(has_column(db, "documents", "owner_user_id"));
  EXPECT_TRUE(has_column(db, "images", "owner_user_id"));
  EXPECT_TRUE(has_column(db, "users", "password_hash"));
  EXPECT_TRUE(has_column(db, "users", "is_admin"));
}

TEST(sqlite_foreign_keys, cascade_delete_document) {
  mwt::db::Database db(":memory:");
  mwt::db::apply_migrations(db);

  const auto now = mwt::util::unix_ms();
  const std::string doc_id = mwt::util::uuid_v4();
  const std::string table_id = mwt::util::uuid_v4();

  db.with_connection([&](sqlite3 *conn) {
    {
      mwt::db::Statement st(
          conn, "INSERT INTO documents (id, name, created_at, updated_at) VALUES (?, ?, ?, ?);");
      st.bind_text(1, doc_id);
      st.bind_text(2, "Doc");
      st.bind_int64(3, now);
      st.bind_int64(4, now);
      st.step();
    }
    {
      mwt::db::Statement st(
          conn,
          "INSERT INTO tables (id, document_id, name, created_at, updated_at) VALUES (?, ?, ?, ?, ?);");
      st.bind_text(1, table_id);
      st.bind_text(2, doc_id);
      st.bind_text(3, "T");
      st.bind_int64(4, now);
      st.bind_int64(5, now);
      st.step();
    }
    return 0;
  });

  EXPECT_EQ(count_rows(db, "SELECT COUNT(*) FROM tables;"), 1);

  db.with_connection([&](sqlite3 *conn) {
    mwt::db::Statement st(conn, "DELETE FROM documents WHERE id = ?;");
    st.bind_text(1, doc_id);
    st.step();
    return 0;
  });

  EXPECT_EQ(count_rows(db, "SELECT COUNT(*) FROM documents;"), 0);
  EXPECT_EQ(count_rows(db, "SELECT COUNT(*) FROM tables;"), 0) << "tables should cascade delete";
}
