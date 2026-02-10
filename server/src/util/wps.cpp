#include "util/wps.h"

#include <cctype>

namespace mwt::util {
namespace {

std::string trim_copy(std::string_view s) {
  std::size_t a = 0;
  while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
  std::size_t b = s.size();
  while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
  return std::string(s.substr(a, b - a));
}

}  // namespace

std::optional<std::string> extract_dispimg_id(std::string_view s0) {
  const std::string s = trim_copy(s0);
  const std::size_t pos = s.find("ID_");
  if (pos == std::string::npos) return std::nullopt;
  std::size_t end = pos;
  while (end < s.size()) {
    const char c = s[end];
    const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
    if (!ok) break;
    ++end;
  }
  if (end <= pos + 3) return std::nullopt;
  return s.substr(pos, end - pos);
}

}  // namespace mwt::util

