#pragma once

/// Password hashing (PBKDF2-HMAC-SHA256), BLAKE2s-256 checksums and random
/// tokens.

#include <cstdint>
#include <string>
#include <string_view>

namespace hyperpix {

[[nodiscard]] std::string random_hex(std::uint64_t bytes);
[[nodiscard]] std::string random_uuid();
/// Hex-encoded BLAKE2s-256 digest (64 lowercase hex characters) of `data`.
[[nodiscard]] std::string blake2s_hex(std::string_view data);

/// Returns "pbkdf2$<iterations>$<salt>$<hash>".
[[nodiscard]] std::string hash_password(std::string_view password);
[[nodiscard]] bool verify_password(std::string_view password, std::string_view encoded);

} // namespace hyperpix
