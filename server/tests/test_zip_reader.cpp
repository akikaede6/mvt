#include <gtest/gtest.h>

#include <string>

#include "util/zip.h"
#include "util/zip_reader.h"

TEST(zip_reader, reads_store_entries) {
  mwt::util::ZipBuilder zb;
  zb.add_file("a.txt", "hello");
  zb.add_file("dir/b.bin", std::string("\x01\x02\x03", 3));

  const std::string zip = zb.finish();

  mwt::util::ZipReader zr(zip);
  EXPECT_TRUE(zr.has("a.txt"));
  EXPECT_TRUE(zr.has("dir/b.bin"));

  EXPECT_EQ(zr.read_file("a.txt"), "hello");
  EXPECT_EQ(zr.read_file("dir/b.bin"), std::string("\x01\x02\x03", 3));
}

