#include <gtest/gtest.h>

#include "util/wps.h"

TEST(Wps, ExtractDispimgIdFromFormula) {
  const std::string s = R"(=DISPIMG(&quot;ID_4E878920E1CF4A33B0BD9D9752C1AF75&quot;,1))";
  auto id = mwt::util::extract_dispimg_id(s);
  ASSERT_TRUE(id.has_value());
  EXPECT_EQ(*id, "ID_4E878920E1CF4A33B0BD9D9752C1AF75");
}

TEST(Wps, ExtractDispimgIdFromBareToken) {
  auto id = mwt::util::extract_dispimg_id("  ID_ABC123_DEF456  ");
  ASSERT_TRUE(id.has_value());
  EXPECT_EQ(*id, "ID_ABC123_DEF456");
}

TEST(Wps, ExtractDispimgIdMissing) {
  auto id = mwt::util::extract_dispimg_id("hello world");
  EXPECT_FALSE(id.has_value());
}

