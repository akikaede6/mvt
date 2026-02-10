#include "util/xlsx.h"

#include "util/zip_reader.h"

#include <cctype>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace mwt::util {
namespace {

std::string xml_unescape(std::string_view s) {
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
    else if (ent == "apos") out.push_back('\'');
    else if (!ent.empty() && ent[0] == '#') {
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
      out.append(s.substr(i, semi - i + 1));
      i = semi + 1;
      continue;
    }

    i = semi + 1;
  }

  return out;
}

std::string_view slice_between(std::string_view s, std::string_view open, std::string_view close,
                               std::size_t start_pos = 0) {
  const std::size_t a = s.find(open, start_pos);
  if (a == std::string_view::npos) return {};
  const std::size_t b = s.find(close, a + open.size());
  if (b == std::string_view::npos) return {};
  return s.substr(a + open.size(), b - (a + open.size()));
}

std::string get_attr(std::string_view tag, std::string_view name) {
  // Looks for name="..." or name='...'
  const std::string key = std::string(name) + "=";
  const std::size_t pos = tag.find(key);
  if (pos == std::string_view::npos) return {};
  std::size_t q = pos + key.size();
  if (q >= tag.size()) return {};
  const char quote = tag[q];
  if (quote != '"' && quote != '\'') return {};
  const std::size_t end = tag.find(quote, q + 1);
  if (end == std::string_view::npos) return {};
  return std::string(tag.substr(q + 1, end - (q + 1)));
}

int col_from_cell_ref(std::string_view r) {
  // e.g. "A1", "BC12"
  std::uint32_t col = 0;
  bool any = false;
  for (char c : r) {
    if (!std::isalpha(static_cast<unsigned char>(c))) break;
    any = true;
    const char u = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    if (u < 'A' || u > 'Z') break;
    col = col * 26u + static_cast<std::uint32_t>(u - 'A' + 1);
  }
  if (!any || col == 0) return -1;
  return static_cast<int>(col - 1);
}

std::vector<std::string> parse_shared_strings(std::string_view xml) {
  std::vector<std::string> out;
  std::size_t pos = 0;
  while (pos < xml.size()) {
    const std::size_t si = xml.find("<si", pos);
    if (si == std::string_view::npos) break;
    const std::size_t si_end = xml.find("</si", si);
    if (si_end == std::string_view::npos) break;
    const std::string_view chunk = xml.substr(si, si_end - si);

    std::string value;
    std::size_t tpos = 0;
    while (tpos < chunk.size()) {
      const std::size_t t = chunk.find("<t", tpos);
      if (t == std::string_view::npos) break;
      const std::size_t gt = chunk.find('>', t);
      if (gt == std::string_view::npos) break;
      const std::size_t t_close = chunk.find("</t", gt + 1);
      if (t_close == std::string_view::npos) break;
      value += xml_unescape(chunk.substr(gt + 1, t_close - (gt + 1)));
      tpos = t_close + 3;
    }

    out.push_back(std::move(value));
    pos = si_end + 4;
  }
  return out;
}

std::vector<std::vector<std::string>> parse_sheet(std::string_view xml, const std::vector<std::string> &shared) {
  std::vector<std::vector<std::string>> rows;

  std::size_t pos = 0;
  while (pos < xml.size()) {
    const std::size_t row_open = xml.find("<row", pos);
    if (row_open == std::string_view::npos) break;
    const std::size_t row_gt = xml.find('>', row_open);
    if (row_gt == std::string_view::npos) break;
    const std::size_t row_close = xml.find("</row", row_gt + 1);
    if (row_close == std::string_view::npos) break;

    const std::string_view row_tag = xml.substr(row_open, row_gt - row_open + 1);
    const std::string r_attr = get_attr(row_tag, "r");
    std::size_t row_idx = rows.size();
    if (!r_attr.empty()) {
      try {
        const long long r = std::stoll(r_attr);
        if (r > 0) row_idx = static_cast<std::size_t>(r - 1);
      } catch (...) {
      }
    }
    if (rows.size() <= row_idx) rows.resize(row_idx + 1);
    auto &row = rows[row_idx];

    const std::string_view row_chunk = xml.substr(row_gt + 1, row_close - (row_gt + 1));
    std::size_t cpos = 0;
    while (cpos < row_chunk.size()) {
      const std::size_t c_open = row_chunk.find("<c", cpos);
      if (c_open == std::string_view::npos) break;
      const std::size_t c_gt = row_chunk.find('>', c_open);
      if (c_gt == std::string_view::npos) break;

      // Handle self-closing <c .../>
      bool self_close = false;
      if (c_gt >= 1 && row_chunk[c_gt - 1] == '/') self_close = true;
      std::size_t c_end = c_gt;
      if (!self_close) {
        const std::size_t c_close = row_chunk.find("</c", c_gt + 1);
        if (c_close == std::string_view::npos) {
          cpos = c_gt + 1;
          continue;
        }
        c_end = c_close;
      }

      const std::string_view c_tag = row_chunk.substr(c_open, c_gt - c_open + 1);
      const std::string cell_ref = get_attr(c_tag, "r");
      const int col = col_from_cell_ref(cell_ref);
      if (col >= 0) {
        if (row.size() < static_cast<std::size_t>(col + 1)) row.resize(static_cast<std::size_t>(col + 1));

        std::string t = get_attr(c_tag, "t");
        for (auto &ch : t) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));

        std::string value;
        if (!self_close) {
          const std::string_view c_inner = row_chunk.substr(c_gt + 1, c_end - (c_gt + 1));
          if (t == "inlineStr" || t == "inlinestr") {
            const std::string_view inner_t = slice_between(c_inner, "<t", "</t", 0);
            if (!inner_t.empty()) {
              // If slice_between matched "<t" we need to skip attributes until '>'
              const std::size_t gt = inner_t.find('>');
              if (gt != std::string_view::npos) value = xml_unescape(inner_t.substr(gt + 1));
            }
          } else {
            const std::string_view v = slice_between(c_inner, "<v>", "</v>", 0);
            if (!v.empty()) value = std::string(v);
          }
        }

        if (t == "s") {
          try {
            const long long idx = std::stoll(value);
            if (idx >= 0 && static_cast<std::size_t>(idx) < shared.size()) value = shared[static_cast<std::size_t>(idx)];
            else value.clear();
          } catch (...) {
            value.clear();
          }
        } else if (t == "b") {
          if (value == "1") value = "TRUE";
          else if (value == "0") value = "FALSE";
        }

        row[static_cast<std::size_t>(col)] = std::move(value);
      }

      cpos = c_gt + 1;
    }

    pos = row_close + 5;
  }

  return rows;
}

std::string pick_sheet_path(const ZipReader &zr) {
  if (zr.has("xl/worksheets/sheet1.xml")) return "xl/worksheets/sheet1.xml";
  std::string best;
  for (const auto &p : zr.list_paths()) {
    if (p.rfind("xl/worksheets/sheet", 0) != 0) continue;
    if (p.size() < 4 || !p.ends_with(".xml")) continue;
    if (best.empty() || p < best) best = p;
  }
  if (best.empty()) throw std::runtime_error("xlsx: missing worksheet (xl/worksheets/sheet*.xml)");
  return best;
}

}  // namespace

std::vector<std::vector<std::string>> parse_xlsx(std::string_view xlsx_bytes) {
  ZipReader zr(xlsx_bytes);

  std::vector<std::string> shared;
  if (zr.has("xl/sharedStrings.xml")) {
    const std::string xml = zr.read_file("xl/sharedStrings.xml");
    shared = parse_shared_strings(xml);
  }

  const std::string sheet_path = pick_sheet_path(zr);
  const std::string sheet_xml = zr.read_file(sheet_path);
  return parse_sheet(sheet_xml, shared);
}

}  // namespace mwt::util

