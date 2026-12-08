#pragma once

/// Password hashing (PBKDF2-HMAC-SHA256) and random tokens.

#include <cstdint>
#include <string>
#include <string_view>

namespace hyperpix {

[[nodiscard]] std::string random_hex(std::uint64_t bytes);
[[nodiscard]] std::string random_uuid();

/// Returns "pbkdf2$<iterations>$<salt>$<hash>".
[[nodiscard]] std::string hash_password(std::string_view password);
[[nodiscard]] bool verify_password(std::string_view password, std::string_view encoded);

} // namespace hyperpix
