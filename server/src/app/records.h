#pragma once

#include <nlohmann/json.hpp>
#include <sqlite3.h>

#include <string>

namespace mwt::app {

struct RecordsPage {
  nlohmann::json items = nlohmann::json::array();
  int total = 0;
};

// Lists records for a table with pagination where limit/offset apply to records,
// not joined record_values rows.
RecordsPage list_table_records(sqlite3 *conn, const std::string &table_id, int limit, int offset);

}  // namespace mwt::app

