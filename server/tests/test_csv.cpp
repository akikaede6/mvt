#include <gtest/gtest.h>

#include <string>

#include "util/csv.h"

TEST(csv, parses_basic_rows) {
  const std::string in = "a,b\r\nc,d\n";
  const auto rows = mwt::util::parse_csv(in);
  ASSERT_EQ(rows.size(), 2u);
  ASSERT_EQ(rows[0].size(), 2u);
  EXPECT_EQ(rows[0][0], "a");
  EXPECT_EQ(rows[0][1], "b");
  ASSERT_EQ(rows[1].size(), 2u);
  EXPECT_EQ(rows[1][0], "c");
  EXPECT_EQ(rows[1][1], "d");
}

TEST(csv, parses_quoted_cells) {
  const std::string in = "\"a,b\",c\n\"x\"\"y\",z";
  const auto rows = mwt::util::parse_csv(in);
  ASSERT_EQ(rows.size(), 2u);
  ASSERT_EQ(rows[0].size(), 2u);
  EXPECT_EQ(rows[0][0], "a,b");
  EXPECT_EQ(rows[0][1], "c");
  ASSERT_EQ(rows[1].size(), 2u);
  EXPECT_EQ(rows[1][0], "x\"y");
  EXPECT_EQ(rows[1][1], "z");
}

TEST(csv, ignores_utf8_bom) {
  const std::string in = std::string("\xEF\xBB\xBF", 3) + "a,b\n";
  const auto rows = mwt::util::parse_csv(in);
  ASSERT_EQ(rows.size(), 1u);
  ASSERT_EQ(rows[0].size(), 2u);
  EXPECT_EQ(rows[0][0], "a");
  EXPECT_EQ(rows[0][1], "b");
}

