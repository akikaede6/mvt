#pragma once

#include <cstdint>

#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace mwt::util {

class ZipReader {
public:
  struct Entry {
    std::string path;
    std::uint16_t compression_method = 0;  // 0=store, 8=deflate
    std::uint32_t crc32 = 0;
    std::uint32_t compressed_size = 0;
    std::uint32_t uncompressed_size = 0;
    std::uint32_t local_header_offset = 0;
    std::uint32_t data_offset = 0;
  };

  explicit ZipReader(std::string_view bytes);

  bool has(std::string_view path) const;
  std::vector<std::string> list_paths() const;
  const Entry *get(std::string_view path) const;

  // Returns uncompressed bytes for the given path.
  // Throws std::runtime_error on errors.
  std::string read_file(std::string_view path) const;

private:
  std::string_view bytes_;
  std::unordered_map<std::string, Entry> entries_;
};

}  // namespace mwt::util

