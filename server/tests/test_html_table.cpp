#include <gtest/gtest.h>

#include <string>

#include "util/html_table.h"

TEST(html_table, parses_simple_table) {
  const std::string html =
      "<html><body>"
      "<table border=\"1\">"
      "<tr><th>Name</th><th>Note</th></tr>"
      "<tr><td>Alice</td><td>1 &amp; 2</td></tr>"
      "<tr><td>Bob</td><td>&lt;ok&gt;</td></tr>"
      "</table>"
      "</body></html>";

  const auto rows = mwt::util::parse_html_table(html);
  ASSERT_EQ(rows.size(), 3u);
  ASSERT_EQ(rows[0].size(), 2u);
  EXPECT_EQ(rows[0][0], "Name");
  EXPECT_EQ(rows[0][1], "Note");
  EXPECT_EQ(rows[1][0], "Alice");
  EXPECT_EQ(rows[1][1], "1 & 2");
  EXPECT_EQ(rows[2][0], "Bob");
  EXPECT_EQ(rows[2][1], "<ok>");
}

