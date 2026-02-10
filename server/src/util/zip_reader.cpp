#include "util/zip_reader.h"

#include <zlib.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>

namespace mwt::util {
namespace {

std::uint16_t read_u16(std::string_view b, std::size_t off) {
  if (off + 2 > b.size()) throw std::runtime_error("zip: unexpected eof");
  return static_cast<std::uint16_t>(static_cast<unsigned char>(b[off])) |
         (static_cast<std::uint16_t>(static_cast<unsigned char>(b[off + 1])) << 8);
}

std::uint32_t read_u32(std::string_view b, std::size_t off) {
  if (off + 4 > b.size()) throw std::runtime_error("zip: unexpected eof");
  return static_cast<std::uint32_t>(static_cast<unsigned char>(b[off])) |
         (static_cast<std::uint32_t>(static_cast<unsigned char>(b[off + 1])) << 8) |
         (static_cast<std::uint32_t>(static_cast<unsigned char>(b[off + 2])) << 16) |
         (static_cast<std::uint32_t>(static_cast<unsigned char>(b[off + 3])) << 24);
}

bool has_dotdot_segment(const std::string &p) {
  // Reject paths like "../x", "a/../b", "..", etc.
  if (p == "..") return true;
  std::size_t start = 0;
  while (start <= p.size()) {
    std::size_t pos = p.find('/', start);
    if (pos == std::string::npos) pos = p.size();
    const std::string_view seg(p.data() + start, pos - start);
    if (seg == "..") return true;
    if (pos == p.size()) break;
    start = pos + 1;
  }
  return false;
}

std::string normalize_zip_path(std::string_view p) {
  std::string out;
  out.reserve(p.size());
  for (char c : p) {
    if (c == '\\') out.push_back('/');
    else out.push_back(c);
  }
  // Strip "./"
  while (out.rfind("./", 0) == 0) out.erase(0, 2);
  return out;
}

std::size_t find_eocd(std::string_view bytes) {
  // End of central directory record:
  //  0: 4  signature 0x06054b50
  //  4: 2  disk number
  //  6: 2  disk start
  //  8: 2  entries on disk
  // 10: 2  total entries
  // 12: 4  central dir size
  // 16: 4  central dir offset
  // 20: 2  comment length
  // 22: n  comment
  static constexpr std::uint32_t kSig = 0x06054b50u;
  if (bytes.size() < 22) throw std::runtime_error("zip: too small");

  const std::size_t max_back = 22 + 0xFFFF;  // per spec, comment length <= 64KB
  const std::size_t start = (bytes.size() > max_back) ? (bytes.size() - max_back) : 0;

  // Search backwards for signature.
  for (std::size_t i = bytes.size() - 22; i + 4 <= bytes.size(); --i) {
    if (read_u32(bytes, i) == kSig) return i;
    if (i == start) break;
  }
  throw std::runtime_error("zip: EOCD not found");
}

std::string inflate_raw_deflate(std::string_view in, std::size_t out_size) {
  std::string out;
  out.resize(out_size);
  if (out_size == 0) return out;

  z_stream strm{};
  strm.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(in.data()));
  strm.avail_in = static_cast<uInt>(in.size());
  strm.next_out = reinterpret_cast<Bytef *>(out.data());
  strm.avail_out = static_cast<uInt>(out.size());

  const int init_rc = inflateInit2(&strm, -MAX_WBITS);
  if (init_rc != Z_OK) throw std::runtime_error("zip: inflateInit2 failed");

  int rc = Z_OK;
  while (rc == Z_OK) {
    rc = inflate(&strm, Z_FINISH);
  }
  inflateEnd(&strm);

  if (rc != Z_STREAM_END) throw std::runtime_error("zip: inflate failed");
  if (strm.total_out != out.size()) throw std::runtime_error("zip: inflate size mismatch");
  return out;
}

}  // namespace

ZipReader::ZipReader(std::string_view bytes) : bytes_(bytes) {
  const std::size_t eocd_off = find_eocd(bytes_);
  const std::uint16_t total_entries = read_u16(bytes_, eocd_off + 10);
  const std::uint32_t cd_size = read_u32(bytes_, eocd_off + 12);
  const std::uint32_t cd_off = read_u32(bytes_, eocd_off + 16);

  if (static_cast<std::size_t>(cd_off) + static_cast<std::size_t>(cd_size) > bytes_.size()) {
    throw std::runtime_error("zip: central directory out of range");
  }

  std::size_t pos = cd_off;
  for (std::uint16_t idx = 0; idx < total_entries; ++idx) {
    if (pos + 46 > bytes_.size()) throw std::runtime_error("zip: central directory truncated");
    const std::uint32_t sig = read_u32(bytes_, pos);
    if (sig != 0x02014b50u) throw std::runtime_error("zip: invalid central directory signature");

    const std::uint16_t flags = read_u16(bytes_, pos + 8);
    const std::uint16_t compression = read_u16(bytes_, pos + 10);
    const std::uint32_t crc32 = read_u32(bytes_, pos + 16);
    const std::uint32_t comp_size = read_u32(bytes_, pos + 20);
    const std::uint32_t uncomp_size = read_u32(bytes_, pos + 24);
    const std::uint16_t name_len = read_u16(bytes_, pos + 28);
    const std::uint16_t extra_len = read_u16(bytes_, pos + 30);
    const std::uint16_t comment_len = read_u16(bytes_, pos + 32);
    const std::uint32_t local_off = read_u32(bytes_, pos + 42);

    if ((flags & 0x0001u) != 0) throw std::runtime_error("zip: encrypted entries not supported");

    const std::size_t name_off = pos + 46;
    const std::size_t after_name = name_off + name_len;
    if (after_name > bytes_.size()) throw std::runtime_error("zip: filename out of range");
    std::string path = normalize_zip_path(bytes_.substr(name_off, name_len));
    if (path.empty()) throw std::runtime_error("zip: empty entry path");
    if (!path.empty() && path[0] == '/') throw std::runtime_error("zip: absolute paths not allowed");
    if (has_dotdot_segment(path)) throw std::runtime_error("zip: '..' path segments not allowed");

    // Skip directory entries (path ends with '/').
    if (!path.empty() && path.back() == '/') {
      pos = after_name + extra_len + comment_len;
      continue;
    }

    // Locate file data via local header.
    const std::size_t lhoff = local_off;
    if (lhoff + 30 > bytes_.size()) throw std::runtime_error("zip: local header out of range");
    const std::uint32_t lsig = read_u32(bytes_, lhoff);
    if (lsig != 0x04034b50u) throw std::runtime_error("zip: invalid local header signature");
    const std::uint16_t l_name_len = read_u16(bytes_, lhoff + 26);
    const std::uint16_t l_extra_len = read_u16(bytes_, lhoff + 28);
    const std::size_t data_off = lhoff + 30 + l_name_len + l_extra_len;
    if (data_off > bytes_.size()) throw std::runtime_error("zip: local data offset out of range");
    if (data_off + comp_size > bytes_.size()) throw std::runtime_error("zip: local data out of range");

    Entry e;
    e.path = path;
    e.compression_method = compression;
    e.crc32 = crc32;
    e.compressed_size = comp_size;
    e.uncompressed_size = uncomp_size;
    e.local_header_offset = local_off;
    e.data_offset = static_cast<std::uint32_t>(data_off);
    entries_[e.path] = std::move(e);

    pos = after_name + extra_len + comment_len;
  }
}

bool ZipReader::has(std::string_view path) const { return entries_.find(std::string(path)) != entries_.end(); }

std::vector<std::string> ZipReader::list_paths() const {
  std::vector<std::string> out;
  out.reserve(entries_.size());
  for (const auto &kv : entries_) out.push_back(kv.first);
  std::sort(out.begin(), out.end());
  return out;
}

const ZipReader::Entry *ZipReader::get(std::string_view path) const {
  auto it = entries_.find(std::string(path));
  if (it == entries_.end()) return nullptr;
  return &it->second;
}

std::string ZipReader::read_file(std::string_view path) const {
  const Entry *e = get(path);
  if (!e) throw std::runtime_error("zip: file not found: " + std::string(path));
  const std::string_view comp = bytes_.substr(e->data_offset, e->compressed_size);

  if (e->compression_method == 0) {
    return std::string(comp);
  }
  if (e->compression_method == 8) {
    return inflate_raw_deflate(comp, e->uncompressed_size);
  }
  throw std::runtime_error("zip: unsupported compression method: " + std::to_string(e->compression_method));
}

}  // namespace mwt::util
