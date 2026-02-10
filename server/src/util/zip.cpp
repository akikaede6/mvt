#include "util/zip.h"

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <utility>

namespace mwt::util {
namespace {

void append_u16(std::string &out, std::uint16_t v) {
  out.push_back(static_cast<char>(v & 0xFF));
  out.push_back(static_cast<char>((v >> 8) & 0xFF));
}

void append_u32(std::string &out, std::uint32_t v) {
  out.push_back(static_cast<char>(v & 0xFF));
  out.push_back(static_cast<char>((v >> 8) & 0xFF));
  out.push_back(static_cast<char>((v >> 16) & 0xFF));
  out.push_back(static_cast<char>((v >> 24) & 0xFF));
}

std::uint32_t crc32_ieee(std::string_view data) {
  std::uint32_t crc = 0xFFFFFFFFu;
  for (unsigned char c : data) {
    crc ^= static_cast<std::uint32_t>(c);
    for (int i = 0; i < 8; ++i) {
      const std::uint32_t mask = (crc & 1u) ? 0xEDB88320u : 0u;
      crc = (crc >> 1) ^ mask;
    }
  }
  return crc ^ 0xFFFFFFFFu;
}

}  // namespace

void ZipBuilder::add_file(std::string path_in_zip, std::string data) {
  if (path_in_zip.empty()) throw std::runtime_error("zip path must not be empty");
  if (path_in_zip[0] == '/' || path_in_zip.find("..") != std::string::npos) {
    throw std::runtime_error("zip path must be relative and must not contain '..'");
  }
  entries_.push_back(Entry{std::move(path_in_zip), std::move(data)});
}

std::string ZipBuilder::finish() const {
  struct CentralEntry {
    std::string path;
    std::uint32_t crc32 = 0;
    std::uint32_t size = 0;
    std::uint32_t offset = 0;
  };

  std::string out;
  out.reserve(1024);

  std::vector<CentralEntry> central;
  central.reserve(entries_.size());

  for (const auto &e : entries_) {
    const std::uint32_t offset = static_cast<std::uint32_t>(out.size());
    const std::uint32_t size = static_cast<std::uint32_t>(e.data.size());
    const std::uint32_t crc = crc32_ieee(e.data);

    // Local file header
    append_u32(out, 0x04034b50u);
    append_u16(out, 20);  // version needed
    append_u16(out, 0);   // flags
    append_u16(out, 0);   // compression: store
    append_u16(out, 0);   // mod time
    append_u16(out, 0);   // mod date
    append_u32(out, crc);
    append_u32(out, size);  // compressed size
    append_u32(out, size);  // uncompressed size
    append_u16(out, static_cast<std::uint16_t>(e.path.size()));
    append_u16(out, 0);  // extra length
    out.append(e.path);
    out.append(e.data);

    central.push_back(CentralEntry{e.path, crc, size, offset});
  }

  const std::uint32_t central_dir_offset = static_cast<std::uint32_t>(out.size());
  std::uint32_t central_dir_size = 0;

  for (const auto &c : central) {
    const std::uint32_t start = static_cast<std::uint32_t>(out.size());

    append_u32(out, 0x02014b50u);
    append_u16(out, 20);  // version made by
    append_u16(out, 20);  // version needed
    append_u16(out, 0);   // flags
    append_u16(out, 0);   // compression: store
    append_u16(out, 0);   // mod time
    append_u16(out, 0);   // mod date
    append_u32(out, c.crc32);
    append_u32(out, c.size);
    append_u32(out, c.size);
    append_u16(out, static_cast<std::uint16_t>(c.path.size()));
    append_u16(out, 0);  // extra length
    append_u16(out, 0);  // comment length
    append_u16(out, 0);  // disk number
    append_u16(out, 0);  // internal attrs
    append_u32(out, 0);  // external attrs
    append_u32(out, c.offset);
    out.append(c.path);

    central_dir_size += static_cast<std::uint32_t>(out.size() - start);
  }

  // End of central directory
  append_u32(out, 0x06054b50u);
  append_u16(out, 0);  // disk number
  append_u16(out, 0);  // central dir start disk
  append_u16(out, static_cast<std::uint16_t>(central.size()));
  append_u16(out, static_cast<std::uint16_t>(central.size()));
  append_u32(out, central_dir_size);
  append_u32(out, central_dir_offset);
  append_u16(out, 0);  // comment length

  return out;
}

}  // namespace mwt::util

