#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace mwt::util {

// Parses a simple HTML table into rows/cells (used for Excel ".xls" HTML exports).
//
// - Looks for the first <table> and reads <tr>/<th>/<td> text content.
// - Strips any nested tags inside cells.
// - Decodes basic HTML entities (&amp; &lt; &gt; &quot; &#...;).
//
// Throws std::runtime_error on malformed input.
std::vector<std::vector<std::string>> parse_html_table(std::string_view html);

}  // namespace mwt::util

