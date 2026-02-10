#include "util/csv.h"

#include <cstddef>
#include <stdexcept>

namespace mwt::util {

std::vector<std::vector<std::string>> parse_csv(std::string_view input) {
  std::size_t i = 0;
  if (input.size() >= 3 && static_cast<unsigned char>(input[0]) == 0xEF &&
      static_cast<unsigned char>(input[1]) == 0xBB && static_cast<unsigned char>(input[2]) == 0xBF) {
    i = 3;  // UTF-8 BOM
  }

  std::vector<std::vector<std::string>> rows;
  std::vector<std::string> row;
  std::string cell;
  cell.reserve(64);

  bool in_quotes = false;

  auto push_cell = [&]() {
    row.push_back(cell);
    cell.clear();
  };
  auto push_row = [&]() {
    rows.push_back(row);
    row.clear();
  };

  while (i < input.size()) {
    const char c = input[i];

    if (in_quotes) {
      if (c == '"') {
        // Either end quote, or escaped quote.
        if (i + 1 < input.size() && input[i + 1] == '"') {
          cell.push_back('"');
          i += 2;
          continue;
        }
        in_quotes = false;
        ++i;
        continue;
      }
      cell.push_back(c);
      ++i;
      continue;
    }

    if (c == '"') {
      in_quotes = true;
      ++i;
      continue;
    }

    if (c == ',') {
      push_cell();
      ++i;
      continue;
    }

    if (c == '\r') {
      push_cell();
      push_row();
      ++i;
      if (i < input.size() && input[i] == '\n') ++i;
      continue;
    }

    if (c == '\n') {
      push_cell();
      push_row();
      ++i;
      continue;
    }

    cell.push_back(c);
    ++i;
  }

  if (in_quotes) throw std::runtime_error("malformed csv: unterminated quoted field");

  // Trailing row (even if file doesn't end with newline).
  if (!row.empty() || !cell.empty()) {
    push_cell();
    push_row();
  }

  return rows;
}

}  // namespace mwt::util
