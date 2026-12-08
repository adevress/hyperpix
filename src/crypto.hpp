#pragma once

/// Password hashing (PBKDF2-HMAC-SHA256), BLAKE2s content checksums and random
/// tokens.

#include <cstdint>
#include <string>
#include <string_view>

namespace hyperpix {

[[nodiscard]] std::string random_hex(std::uint64_t bytes);
[[nodiscard]] std::string random_uuid();

/// Hex-encoded BLAKE2s-256 digest (64 characters) of a picture's content. The
/// account-wide duplicate detection keys on it; BLAKE2s is faster than SHA-256
/// on the software path and is available directly in OpenSSL.
[[nodiscard]] std::string blake2s_hex(std::string_view data);

/// Returns "pbkdf2$<iterations>$<salt>$<hash>".
[[nodiscard]] std::string hash_password(std::string_view password);
[[nodiscard]] bool verify_password(std::string_view password, std::string_view encoded);

} // namespace hyperpix
