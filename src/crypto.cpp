#include "crypto.hpp"

#include <array>
#include <charconv>
#include <cstring>
#include <optional>
#include <system_error>
#include <vector>

#include <openssl/evp.h>
#include <openssl/rand.h>

#include <fmt/format.h>

namespace hyperpix {

namespace {

constexpr std::int32_t k_pbkdf2_iterations = 120'000;
constexpr std::uint64_t k_salt_bytes = 16;
constexpr std::uint64_t k_hash_bytes = 32;

std::string to_hex(const std::uint8_t* data, std::uint64_t size) {
  static constexpr std::string_view k_hex = "0123456789abcdef";
  std::string out;
  out.reserve(static_cast<std::size_t>(size) * 2);
  for (std::uint64_t i = 0; i < size; i += 1) {
    out.push_back(k_hex[data[i] >> 4]);
    out.push_back(k_hex[data[i] & 0x0F]);
  }
  return out;
}

std::optional<std::string> from_hex(std::string_view text) {
  if (text.size() % 2 != 0) {
    return std::nullopt;
  }
  std::string out;
  out.reserve(text.size() / 2);
  for (std::uint64_t i = 0; i < text.size(); i += 2) {
    const auto nibble = [](char c) -> std::int32_t {
      if (c >= '0' && c <= '9') {
        return c - '0';
      }
      if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
      }
      if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
      }
      return -1;
    };
    const std::int32_t hi = nibble(text[i]);
    const std::int32_t lo = nibble(text[i + 1]);
    if (hi < 0 || lo < 0) {
      return std::nullopt;
    }
    out.push_back(static_cast<char>((hi << 4) | lo));
  }
  return out;
}

std::vector<std::string> split_on_dollar(std::string_view text) {
  std::vector<std::string> result;
  std::uint64_t start = 0;
  for (std::uint64_t i = 0; i <= text.size(); i += 1) {
    if (i == text.size() || text[i] == '$') {
      result.emplace_back(text.substr(static_cast<std::size_t>(start), static_cast<std::size_t>(i - start)));
      start = i + 1;
    }
  }
  return result;
}

} // namespace

std::string random_hex(std::uint64_t bytes) {
  std::string raw(static_cast<std::size_t>(bytes), '\0');
  RAND_bytes(reinterpret_cast<unsigned char*>(raw.data()), static_cast<int>(raw.size())); // C API boundary
  return to_hex(reinterpret_cast<const std::uint8_t*>(raw.data()), static_cast<std::uint64_t>(raw.size()));
}

std::string random_uuid() {
  std::array<std::uint8_t, 16> bytes{};
  RAND_bytes(reinterpret_cast<unsigned char*>(bytes.data()), static_cast<int>(bytes.size())); // C API boundary
  bytes[6] = static_cast<std::uint8_t>((bytes[6] & 0x0F) | 0x40);
  bytes[8] = static_cast<std::uint8_t>((bytes[8] & 0x3F) | 0x80);
  const std::string hex = to_hex(bytes.data(), bytes.size());
  return fmt::format("{}-{}-{}-{}-{}", hex.substr(0, 8), hex.substr(8, 4), hex.substr(12, 4), hex.substr(16, 4),
                     hex.substr(20, 12));
}

std::string blake2s_hex(std::string_view data) {
  std::array<std::uint8_t, EVP_MAX_MD_SIZE> digest{};
  unsigned int length = 0; // C API boundary: EVP_DigestFinal_ex writes an unsigned int
  EVP_MD_CTX* ctx = EVP_MD_CTX_new();
  if (ctx == nullptr) {
    return {};
  }
  EVP_DigestInit_ex(ctx, EVP_blake2s256(), nullptr);
  EVP_DigestUpdate(ctx, data.data(), data.size());
  EVP_DigestFinal_ex(ctx, reinterpret_cast<unsigned char*>(digest.data()), &length); // C API boundary
  EVP_MD_CTX_free(ctx);
  return to_hex(digest.data(), static_cast<std::uint64_t>(length));
}

std::string hash_password(std::string_view password) {
  std::array<std::uint8_t, k_salt_bytes> salt{};
  RAND_bytes(reinterpret_cast<unsigned char*>(salt.data()), static_cast<int>(salt.size())); // C API boundary
  std::array<std::uint8_t, k_hash_bytes> hash{};
  PKCS5_PBKDF2_HMAC(password.data(), static_cast<int>(password.size()), // C API boundary
                    reinterpret_cast<const unsigned char*>(salt.data()), static_cast<int>(salt.size()),
                    k_pbkdf2_iterations, EVP_sha256(), static_cast<int>(hash.size()),
                    reinterpret_cast<unsigned char*>(hash.data()));
  return fmt::format("pbkdf2${}${}${}", k_pbkdf2_iterations, to_hex(salt.data(), salt.size()),
                     to_hex(hash.data(), hash.size()));
}

bool verify_password(std::string_view password, std::string_view encoded) {
  const std::vector<std::string> parts = split_on_dollar(encoded);
  if (parts.size() != 4 || parts[0] != "pbkdf2") {
    return false;
  }
  std::int32_t iterations = 0;
  const std::string& iteration_text = parts[1];
  const auto parsed =
      std::from_chars(iteration_text.data(), iteration_text.data() + iteration_text.size(), iterations);
  if (parsed.ec != std::errc{} || parsed.ptr != iteration_text.data() + iteration_text.size()) {
    return false;
  }
  if (iterations <= 0) {
    return false;
  }
  const auto salt = from_hex(parts[2]);
  const auto expected = from_hex(parts[3]);
  if (!salt.has_value() || !expected.has_value()) {
    return false;
  }
  std::array<std::uint8_t, k_hash_bytes> hash{};
  PKCS5_PBKDF2_HMAC(password.data(), static_cast<int>(password.size()), // C API boundary
                    reinterpret_cast<const unsigned char*>(salt->data()), static_cast<int>(salt->size()), iterations,
                    EVP_sha256(), static_cast<int>(hash.size()), reinterpret_cast<unsigned char*>(hash.data()));
  if (expected->size() != hash.size()) {
    return false;
  }
  return CRYPTO_memcmp(hash.data(), expected->data(), hash.size()) == 0;
}

} // namespace hyperpix
