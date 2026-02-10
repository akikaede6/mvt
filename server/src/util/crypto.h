#pragma once

#include <cstddef>
#include <cstdint>

#include <string>
#include <string_view>
#include <vector>

namespace mwt::util {

// Returns lowercase hex string for cryptographically secure random bytes.
// Throws std::runtime_error on failure.
std::string random_hex(std::size_t num_bytes);

// Password storage format:
//   pbkdf2_sha256$<iterations>$<salt_hex>$<dk_hex>
//
// - salt: 16 bytes
// - dk: 32 bytes
std::string password_hash_pbkdf2_sha256(std::string_view password, int iterations = 120000);

bool password_verify_pbkdf2_sha256(std::string_view password, std::string_view encoded);

}  // namespace mwt::util

