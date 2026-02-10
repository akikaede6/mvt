#pragma once

#include <cstdint>

#include <string>
#include <string_view>
#include <vector>

namespace mwt::util {

class ZipBuilder {
public:
  // Adds a file entry to the zip. Path must be relative and use forward slashes.
  // Data is stored (no compression) for simplicity.
  void add_file(std::string path_in_zip, std::string data);

  // Finalizes the zip and returns the binary bytes.
  std::string finish() const;

private:
  struct Entry {
    std::string path;
    std::string data;
  };

  std::vector<Entry> entries_;
};

}  // namespace mwt::util

