#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace mwt::util {

// Parses a CSV document into rows/cells.
//
// - Separator: comma (,)
// - Quote: double-quote (")
// - Escaped quote inside quoted field: ""
// - Newlines are supported inside quoted fields.
// - UTF-8 BOM at beginning is ignored.
//
// Throws std::runtime_error on malformed CSV.
std::vector<std::vector<std::string>> parse_csv(std::string_view input);

}  // namespace mwt::util

