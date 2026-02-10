#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace mwt::util {

// Parses a minimal subset of .xlsx (Office Open XML).
//
// Supported:
// - First worksheet (sheet1.xml or first xl/worksheets/sheet*.xml)
// - Shared strings (t="s")
// - Inline strings (t="inlineStr")
// - Numbers/booleans are returned as raw text
//
// Returns rows where the first row is typically the header.
// Throws std::runtime_error on parse errors.
std::vector<std::vector<std::string>> parse_xlsx(std::string_view xlsx_bytes);

}  // namespace mwt::util

