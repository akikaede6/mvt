#include <gtest/gtest.h>

#include <sqlite3.h>

#include <string>
#include <vector>

#include "app/records.h"
#include "db/database.h"
#include "db/migrations.h"
#include "util/time.h"
#include "util/uuid.h"

TEST(records_pagination, limit_applies_to_records_not_join_rows) {
  mwt::db::Database db(":memory:");
  mwt::db::apply_migrations(db);

  const auto now = mwt::util::unix_ms();
  const std::string doc_id = mwt::util::uuid_v4();
  const std::string table_id = mwt::util::uuid_v4();

  std::vector<std::string> field_ids;
  for (int i = 0; i < 5; ++i) field_ids.push_back(mwt::util::uuid_v4());

  std::vector<std::string> record_ids;
  for (int i = 0; i < 3; ++i) record_ids.push_back(mwt::util::uuid_v4());

  db.with_connection([&](sqlite3 *conn) {
    {
      mwt::db::Statement st(
          conn,
          "INSERT INTO documents (id, owner_user_id, name, created_at, updated_at) VALUES (?, ?, ?, ?, ?);");
      st.bind_text(1, doc_id);
      st.bind_text(2, "");
      st.bind_text(3, "Doc");
      st.bind_int64(4, now);
      st.bind_int64(5, now);
      st.step();
    }
    {
      mwt::db::Statement st(
          conn, "INSERT INTO tables (id, document_id, name, created_at, updated_at) VALUES (?, ?, ?, ?, ?);");
      st.bind_text(1, table_id);
      st.bind_text(2, doc_id);
      st.bind_text(3, "T");
      st.bind_int64(4, now);
      st.bind_int64(5, now);
      st.step();
    }
    {
      mwt::db::Statement st(conn,
                            "INSERT INTO fields (id, table_id, name, type, is_required, options_json, created_at, "
                            "updated_at) VALUES (?, ?, ?, ?, ?, ?, ?, ?);");
      for (std::size_t i = 0; i < field_ids.size(); ++i) {
        st.bind_text(1, field_ids[i]);
        st.bind_text(2, table_id);
        st.bind_text(3, "F" + std::to_string(i + 1));
        st.bind_text(4, "string");
        st.bind_int(5, 0);
        st.bind_text(6, "{}");
        st.bind_int64(7, now);
        st.bind_int64(8, now);
        st.step();
        st.reset();
      }
    }

    mwt::db::Statement st_rec(
        conn, "INSERT INTO records (id, table_id, created_at, updated_at) VALUES (?, ?, ?, ?);");
    mwt::db::Statement st_val(
        conn,
        "INSERT INTO record_values (record_id, field_id, value_json, updated_at) VALUES (?, ?, ?, ?);");

    for (int i = 0; i < 3; ++i) {
      const int64_t ts = now + i;
      const std::string &rid = record_ids[static_cast<std::size_t>(i)];
      st_rec.bind_text(1, rid);
      st_rec.bind_text(2, table_id);
      st_rec.bind_int64(3, ts);
      st_rec.bind_int64(4, ts);
      st_rec.step();
      st_rec.reset();

      for (std::size_t f = 0; f < field_ids.size(); ++f) {
        const std::string value_json = "\"R" + std::to_string(i + 1) + "F" + std::to_string(f + 1) + "\"";
        st_val.bind_text(1, rid);
        st_val.bind_text(2, field_ids[f]);
        st_val.bind_text(3, value_json);
        st_val.bind_int64(4, ts);
        st_val.step();
        st_val.reset();
      }
    }

    return 0;
  });

  const auto page1 = db.with_connection([&](sqlite3 *conn) { return mwt::app::list_table_records(conn, table_id, 2, 0); });
  ASSERT_TRUE(page1.items.is_array());
  EXPECT_EQ(page1.total, 3);
  ASSERT_EQ(page1.items.size(), 2);

  EXPECT_EQ(page1.items[0]["id"].get<std::string>(), record_ids[2]);
  EXPECT_EQ(page1.items[1]["id"].get<std::string>(), record_ids[1]);
  EXPECT_EQ(page1.items[0]["values"].size(), field_ids.size());
  EXPECT_EQ(page1.items[1]["values"].size(), field_ids.size());

  const auto page2 = db.with_connection([&](sqlite3 *conn) { return mwt::app::list_table_records(conn, table_id, 2, 2); });
  ASSERT_TRUE(page2.items.is_array());
  EXPECT_EQ(page2.total, 3);
  ASSERT_EQ(page2.items.size(), 1);
  EXPECT_EQ(page2.items[0]["id"].get<std::string>(), record_ids[0]);
  EXPECT_EQ(page2.items[0]["values"].size(), field_ids.size());
}

