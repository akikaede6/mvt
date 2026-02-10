#include "app/records.h"

#include "db/database.h"

#include <unordered_map>

namespace mwt::app {
namespace {

using nlohmann::json;

}  // namespace

RecordsPage list_table_records(sqlite3 *conn, const std::string &table_id, int limit, int offset) {
  RecordsPage out;

  {
    mwt::db::Statement st(conn, "SELECT COUNT(*) FROM records WHERE table_id = ?;");
    st.bind_text(1, table_id);
    if (st.step()) out.total = st.column_int(0);
  }

  json records = json::array();
  std::unordered_map<std::string, std::size_t> index;

  mwt::db::Statement st(
      conn,
      "WITH paged AS ( "
      "  SELECT id, created_at, updated_at "
      "  FROM records "
      "  WHERE table_id = ? "
      "  ORDER BY created_at DESC, id DESC "
      "  LIMIT ? OFFSET ? "
      ") "
      "SELECT p.id, p.created_at, p.updated_at, rv.field_id, rv.value_json "
      "FROM paged p LEFT JOIN record_values rv ON rv.record_id = p.id "
      "ORDER BY p.created_at DESC, p.id DESC, rv.field_id ASC;");
  st.bind_text(1, table_id);
  st.bind_int(2, limit);
  st.bind_int(3, offset);

  while (st.step()) {
    const std::string rid = st.column_text(0);
    auto it = index.find(rid);
    if (it == index.end()) {
      json rec = {{"id", rid},
                  {"table_id", table_id},
                  {"created_at", st.column_int64(1)},
                  {"updated_at", st.column_int64(2)},
                  {"values", json::object()}};
      records.push_back(rec);
      index[rid] = records.size() - 1;
      it = index.find(rid);
    }

    const std::string field_id = st.column_text(3);
    if (!field_id.empty()) {
      json v = json::parse(st.column_text(4), nullptr, false);
      if (v.is_discarded()) v = nullptr;
      records[it->second]["values"][field_id] = v;
    }
  }

  out.items = std::move(records);
  return out;
}

}  // namespace mwt::app

