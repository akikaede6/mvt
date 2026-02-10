#include <gtest/gtest.h>

#include <string>

#include "util/crypto.h"

TEST(crypto, random_hex_length) {
  const std::string t = mwt::util::random_hex(32);
  EXPECT_EQ(t.size(), 64u);
  for (char c : t) {
    EXPECT_TRUE((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')) << c;
  }
}

TEST(crypto, password_hash_and_verify) {
  const std::string password = "CorrectHorseBatteryStaple";
  const std::string encoded = mwt::util::password_hash_pbkdf2_sha256(password, 10'000);

  EXPECT_TRUE(mwt::util::password_verify_pbkdf2_sha256(password, encoded));
  EXPECT_FALSE(mwt::util::password_verify_pbkdf2_sha256("wrong", encoded));
  EXPECT_FALSE(mwt::util::password_verify_pbkdf2_sha256("", encoded));
}

