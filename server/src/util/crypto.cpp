#include "util/crypto.h"

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

#include <algorithm>
#include <cctype>
#include <stdexcept>

namespace mwt::util {
namespace {

std::string hex_encode(const std::vector<std::uint8_t> &bytes) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  out.resize(bytes.size() * 2);
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    out[i * 2 + 0] = kHex[(bytes[i] >> 4) & 0xF];
    out[i * 2 + 1] = kHex[bytes[i] & 0xF];
  }
  return out;
}

std::uint8_t hex_value(char c) {
  if (c >= '0' && c <= '9') return static_cast<std::uint8_t>(c - '0');
  if (c >= 'a' && c <= 'f') return static_cast<std::uint8_t>(10 + (c - 'a'));
  if (c >= 'A' && c <= 'F') return static_cast<std::uint8_t>(10 + (c - 'A'));
  throw std::runtime_error("invalid hex");
}

std::vector<std::uint8_t> hex_decode(std::string_view hex) {
  if (hex.size() % 2 != 0) throw std::runtime_error("invalid hex length");
  std::vector<std::uint8_t> out;
  out.resize(hex.size() / 2);
  for (std::size_t i = 0; i < out.size(); ++i) {
    const char hi = hex[i * 2 + 0];
    const char lo = hex[i * 2 + 1];
    out[i] = static_cast<std::uint8_t>((hex_value(hi) << 4) | hex_value(lo));
  }
  return out;
}

std::vector<std::string_view> split_dollar(std::string_view s) {
  std::vector<std::string_view> out;
  std::size_t start = 0;
  while (start <= s.size()) {
    std::size_t pos = s.find('$', start);
    if (pos == std::string_view::npos) {
      out.push_back(s.substr(start));
      break;
    }
    out.push_back(s.substr(start, pos - start));
    start = pos + 1;
  }
  return out;
}

bool pbkdf2_sha256(std::string_view password, const std::vector<std::uint8_t> &salt, int iterations,
                   std::vector<std::uint8_t> &out_key) {
  if (out_key.empty()) return false;
  if (iterations <= 0) return false;
  const int ok =
      PKCS5_PBKDF2_HMAC(password.data(), static_cast<int>(password.size()), salt.data(),
                        static_cast<int>(salt.size()), iterations, EVP_sha256(),
                        static_cast<int>(out_key.size()), out_key.data());
  return ok == 1;
}

}  // namespace

std::string random_hex(std::size_t num_bytes) {
  std::vector<std::uint8_t> buf;
  buf.resize(num_bytes);
  if (num_bytes > 0) {
    const int ok = RAND_bytes(buf.data(), static_cast<int>(buf.size()));
    if (ok != 1) throw std::runtime_error("RAND_bytes failed");
  }
  return hex_encode(buf);
}

std::string password_hash_pbkdf2_sha256(std::string_view password, int iterations) {
  if (password.empty()) throw std::runtime_error("password must not be empty");
  if (iterations < 10'000) iterations = 10'000;  // prevent accidental weak config

  std::vector<std::uint8_t> salt;
  salt.resize(16);
  if (RAND_bytes(salt.data(), static_cast<int>(salt.size())) != 1) {
    throw std::runtime_error("RAND_bytes failed");
  }

  std::vector<std::uint8_t> dk;
  dk.resize(32);
  if (!pbkdf2_sha256(password, salt, iterations, dk)) {
    throw std::runtime_error("PBKDF2 failed");
  }

  return "pbkdf2_sha256$" + std::to_string(iterations) + "$" + hex_encode(salt) + "$" + hex_encode(dk);
}

bool password_verify_pbkdf2_sha256(std::string_view password, std::string_view encoded) {
  if (password.empty()) return false;

  auto parts = split_dollar(encoded);
  if (parts.size() != 4) return false;
  if (parts[0] != "pbkdf2_sha256") return false;

  int iterations = 0;
  try {
    iterations = std::stoi(std::string(parts[1]));
  } catch (...) {
    return false;
  }
  if (iterations <= 0) return false;

  std::vector<std::uint8_t> salt;
  std::vector<std::uint8_t> dk_expected;
  try {
    salt = hex_decode(parts[2]);
    dk_expected = hex_decode(parts[3]);
  } catch (...) {
    return false;
  }
  if (salt.size() < 8) return false;
  if (dk_expected.size() < 16) return false;

  std::vector<std::uint8_t> dk;
  dk.resize(dk_expected.size());
  if (!pbkdf2_sha256(password, salt, iterations, dk)) return false;

  return CRYPTO_memcmp(dk.data(), dk_expected.data(), dk_expected.size()) == 0;
}

}  // namespace mwt::util

