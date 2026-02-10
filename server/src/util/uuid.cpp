#include "util/uuid.h"

#include <array>
#include <cstdint>
#include <random>
#include <sstream>

namespace mwt::util {

static char hex_digit(uint8_t v) {
  static constexpr char kHex[] = "0123456789abcdef";
  return kHex[v & 0x0F];
}

std::string uuid_v4() {
  std::array<uint8_t, 16> bytes{};
  {
    std::random_device rd;
    std::mt19937_64 gen(rd());
    std::uniform_int_distribution<uint32_t> dist32(0, 0xFFFFFFFFu);
    for (size_t i = 0; i < bytes.size(); i += 4) {
      uint32_t v = dist32(gen);
      bytes[i + 0] = static_cast<uint8_t>((v >> 0) & 0xFF);
      bytes[i + 1] = static_cast<uint8_t>((v >> 8) & 0xFF);
      bytes[i + 2] = static_cast<uint8_t>((v >> 16) & 0xFF);
      bytes[i + 3] = static_cast<uint8_t>((v >> 24) & 0xFF);
    }
  }

  // Set version (4) and variant (RFC 4122).
  bytes[6] = static_cast<uint8_t>((bytes[6] & 0x0F) | 0x40);
  bytes[8] = static_cast<uint8_t>((bytes[8] & 0x3F) | 0x80);

  std::string out;
  out.reserve(36);
  for (size_t i = 0; i < bytes.size(); ++i) {
    if (i == 4 || i == 6 || i == 8 || i == 10) out.push_back('-');
    out.push_back(hex_digit(bytes[i] >> 4));
    out.push_back(hex_digit(bytes[i]));
  }
  return out;
}

}  // namespace mwt::util

