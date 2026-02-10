#include "util/html_table.h"

#include <cctype>
#include <cstddef>
#include <cstdint>
#include <stdexcept>

namespace mwt::util {
namespace {

std::string_view trim_view(std::string_view s) {
  std::size_t a = 0;
  while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
  std::size_t b = s.size();
  while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
  return s.substr(a, b - a);
}

bool starts_with_icase(std::string_view s, std::string_view p) {
  if (s.size() < p.size()) return false;
  for (std::size_t i = 0; i < p.size(); ++i) {
    const char a = static_cast<char>(std::tolower(static_cast<unsigned char>(s[i])));
    const char b = static_cast<char>(std::tolower(static_cast<unsigned char>(p[i])));
    if (a != b) return false;
  }
  return true;
}

std::string strip_tags(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  bool in_tag = false;
  for (char c : s) {
    if (c == '<') {
      in_tag = true;
      continue;
    }
    if (c == '>') {
      in_tag = false;
      continue;
    }
    if (!in_tag) out.push_back(c);
  }
  return out;
}

std::string html_unescape(std::string_view s) {
  std::string out;
  out.reserve(s.size());

  auto hex_val = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
  };

  for (std::size_t i = 0; i < s.size();) {
    if (s[i] != '&') {
      out.push_back(s[i++]);
      continue;
    }
    const std::size_t semi = s.find(';', i + 1);
    if (semi == std::string_view::npos) {
      out.push_back(s[i++]);
      continue;
    }
    const std::string_view ent = s.substr(i + 1, semi - (i + 1));
    if (ent == "amp") out.push_back('&');
    else if (ent == "lt") out.push_back('<');
    else if (ent == "gt") out.push_back('>');
    else if (ent == "quot") out.push_back('"');
    else if (ent == "#039") out.push_back('\'');
    else if (!ent.empty() && ent[0] == '#') {
      // numeric entity
      std::uint32_t code = 0;
      bool ok = false;
      if (ent.size() >= 2 && (ent[1] == 'x' || ent[1] == 'X')) {
        ok = true;
        for (std::size_t j = 2; j < ent.size(); ++j) {
          int v = hex_val(ent[j]);
          if (v < 0) {
            ok = false;
            break;
          }
          code = (code << 4) | static_cast<std::uint32_t>(v);
        }
      } else {
        ok = true;
        for (std::size_t j = 1; j < ent.size(); ++j) {
          char c = ent[j];
          if (c < '0' || c > '9') {
            ok = false;
            break;
          }
          code = code * 10u + static_cast<std::uint32_t>(c - '0');
        }
      }

      if (ok && code > 0) {
        // encode as UTF-8
        if (code <= 0x7Fu) {
          out.push_back(static_cast<char>(code));
        } else if (code <= 0x7FFu) {
          out.push_back(static_cast<char>(0xC0u | ((code >> 6) & 0x1Fu)));
          out.push_back(static_cast<char>(0x80u | (code & 0x3Fu)));
        } else if (code <= 0xFFFFu) {
          out.push_back(static_cast<char>(0xE0u | ((code >> 12) & 0x0Fu)));
          out.push_back(static_cast<char>(0x80u | ((code >> 6) & 0x3Fu)));
          out.push_back(static_cast<char>(0x80u | (code & 0x3Fu)));
        } else if (code <= 0x10FFFFu) {
          out.push_back(static_cast<char>(0xF0u | ((code >> 18) & 0x07u)));
          out.push_back(static_cast<char>(0x80u | ((code >> 12) & 0x3Fu)));
          out.push_back(static_cast<char>(0x80u | ((code >> 6) & 0x3Fu)));
          out.push_back(static_cast<char>(0x80u | (code & 0x3Fu)));
        }
      }
    } else {
      // unknown entity, keep as-is
      out.append(s.substr(i, semi - i + 1));
      i = semi + 1;
      continue;
    }

    i = semi + 1;
  }

  return out;
}

}  // namespace

std::vector<std::vector<std::string>> parse_html_table(std::string_view html) {
  // Find first <table
  std::size_t table_pos = std::string_view::npos;
  for (std::size_t p = 0; p + 6 <= html.size(); ++p) {
    if (html[p] == '<' && starts_with_icase(html.substr(p + 1), "table")) {
      table_pos = p;
      break;
    }
  }
  if (table_pos == std::string_view::npos) throw std::runtime_error("no <table> found");

  const std::size_t table_end = html.find("</table", table_pos);
  if (table_end == std::string_view::npos) throw std::runtime_error("malformed html: missing </table>");

  const std::string_view table = html.substr(table_pos, table_end - table_pos);
  std::vector<std::vector<std::string>> rows;

  std::size_t pos = 0;
  while (pos < table.size()) {
    std::size_t tr = std::string_view::npos;
    for (std::size_t p = pos; p + 3 <= table.size(); ++p) {
      if (table[p] == '<' && starts_with_icase(table.substr(p + 1), "tr")) {
        tr = p;
        break;
      }
    }
    if (tr == std::string_view::npos) break;
    std::size_t tr_close = table.find("</tr", tr);
    if (tr_close == std::string_view::npos) throw std::runtime_error("malformed html: missing </tr>");
    std::string_view tr_chunk = table.substr(tr, tr_close - tr);

    std::vector<std::string> row;
    std::size_t cpos = 0;
    while (cpos < tr_chunk.size()) {
      std::size_t cell_open = std::string_view::npos;
      bool is_th = false;
      for (std::size_t p = cpos; p + 3 <= tr_chunk.size(); ++p) {
        if (tr_chunk[p] != '<') continue;
        if (starts_with_icase(tr_chunk.substr(p + 1), "td")) {
          cell_open = p;
          is_th = false;
          break;
        }
        if (starts_with_icase(tr_chunk.substr(p + 1), "th")) {
          cell_open = p;
          is_th = true;
          break;
        }
      }
      if (cell_open == std::string_view::npos) break;
      std::size_t gt = tr_chunk.find('>', cell_open);
      if (gt == std::string_view::npos) throw std::runtime_error("malformed html: bad cell tag");

      const std::string_view close_tag = is_th ? "</th" : "</td";
      std::size_t cell_close = tr_chunk.find(close_tag, gt + 1);
      if (cell_close == std::string_view::npos) throw std::runtime_error("malformed html: missing cell close tag");

      std::string inner = strip_tags(tr_chunk.substr(gt + 1, cell_close - (gt + 1)));
      inner = html_unescape(trim_view(inner));
      row.push_back(std::move(inner));

      cpos = cell_close + close_tag.size();
    }

    if (!row.empty()) rows.push_back(std::move(row));
    pos = tr_close + 4;
  }

  return rows;
}

}  // namespace mwt::util
