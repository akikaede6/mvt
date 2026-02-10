#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <unordered_map>

#include "util/zip.h"

namespace {

std::uint16_t read_u16(const std::string &s, std::size_t off) {
  return static_cast<std::uint16_t>(static_cast<unsigned char>(s[off + 0]) |
                                    (static_cast<unsigned char>(s[off + 1]) << 8));
}

std::uint32_t read_u32(const std::string &s, std::size_t off) {
  return static_cast<std::uint32_t>(static_cast<unsigned char>(s[off + 0]) |
                                    (static_cast<unsigned char>(s[off + 1]) << 8) |
                                    (static_cast<unsigned char>(s[off + 2]) << 16) |
                                    (static_cast<unsigned char>(s[off + 3]) << 24));
}

std::unordered_map<std::string, std::string> parse_local_files(const std::string &zip) {
  std::unordered_map<std::string, std::string> out;
  std::size_t pos = 0;
  while (pos + 4 <= zip.size()) {
    const std::uint32_t sig = read_u32(zip, pos);
    if (sig != 0x04034b50u) break;  // local file header
    if (pos + 30 > zip.size()) break;
    const std::uint32_t comp_size = read_u32(zip, pos + 18);
    const std::uint16_t name_len = read_u16(zip, pos + 26);
    const std::uint16_t extra_len = read_u16(zip, pos + 28);
    const std::size_t name_off = pos + 30;
    const std::size_t data_off = name_off + name_len + extra_len;
    if (data_off + comp_size > zip.size()) break;
    const std::string name = zip.substr(name_off, name_len);
    const std::string data = zip.substr(data_off, comp_size);
    out[name] = data;
    pos = data_off + comp_size;
  }
  return out;
}

}  // namespace

TEST(zip, store_adds_files) {
  mwt::util::ZipBuilder zb;
  zb.add_file("a.txt", "hello");
  zb.add_file("dir/b.bin", std::string("\x01\x02\x03", 3));
  const std::string zip = zb.finish();

  ASSERT_GE(zip.size(), 50u);
  EXPECT_EQ(zip.rfind("PK", 0), 0u);  // zip signature starts with PK

  const auto files = parse_local_files(zip);
  ASSERT_EQ(files.size(), 2u);
  EXPECT_EQ(files.at("a.txt"), "hello");
  EXPECT_EQ(files.at("dir/b.bin"), std::string("\x01\x02\x03", 3));
}

