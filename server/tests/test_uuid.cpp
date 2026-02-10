#include <gtest/gtest.h>

#include <regex>
#include <string>

#include "util/uuid.h"

TEST(uuid_v4, format) {
  const std::string id = mwt::util::uuid_v4();
  ASSERT_EQ(id.size(), 36u);

  const std::regex re(
      "^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$");
  EXPECT_TRUE(std::regex_match(id, re)) << id;
}

