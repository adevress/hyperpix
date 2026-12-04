#include "crypto.hpp"

#include <array>
#include <cstring>
#include <optional>
#include <vector>

#include <openssl/evp.h>
#include <openssl/rand.h>

#include <fmt/format.h>

namespace hyperpix {

namespace {

constexpr std::int32_t k_pbkdf2_iterations = 120'000;
constexpr std::uint64_t k_salt_bytes = 16;
constexpr std::uint64_t k_hash_bytes = 32;

std::string to_hex(const unsigned char* data, std::uint64_t size) {
  static constexpr char k_hex[] = "0123456789abcdef";
  std::string out;
  out.reserve(size * 2);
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
    const auto nibble = [](char c) -> int {
      if (c >= '0' && c <= '9') return c - '0';
      if (c >= 'a' && c <= 'f') return c - 'a' + 10;
      if (c >= 'A' && c <= 'F') return c - 'A' + 10;
      return -1;
    };
    const int hi = nibble(text[i]);
    const int lo = nibble(text[i + 1]);
    if (hi < 0 || lo < 0) {
      return std::nullopt;
    }
    out.push_back(static_cast<char>((hi << 4) | lo));
  }
  return out;
}

} // namespace

std::string random_hex(std::uint64_t bytes) {
  std::string raw(static_cast<std::size_t>(bytes), '\0');
  RAND_bytes(reinterpret_cast<unsigned char*>(raw.data()), static_cast<int>(raw.size()));
  return to_hex(reinterpret_cast<const unsigned char*>(raw.data()), static_cast<std::uint64_t>(raw.size()));
}

std::string random_uuid() {
  std::array<unsigned char, 16> bytes{};
  RAND_bytes(bytes.data(), static_cast<int>(bytes.size()));
  bytes[6] = static_cast<unsigned char>((bytes[6] & 0x0F) | 0x40);
  bytes[8] = static_cast<unsigned char>((bytes[8] & 0x3F) | 0x80);
  const std::string hex = to_hex(bytes.data(), bytes.size());
  return fmt::format("{}-{}-{}-{}-{}", hex.substr(0, 8), hex.substr(8, 4), hex.substr(12, 4), hex.substr(16, 4),
                     hex.substr(20, 12));
}

std::string sha256_hex(std::string_view data) {
  std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
  unsigned int length = 0;
  EVP_MD_CTX* ctx = EVP_MD_CTX_new();
  if (ctx == nullptr) {
    return {};
  }
  EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr);
  EVP_DigestUpdate(ctx, data.data(), data.size());
  EVP_DigestFinal_ex(ctx, digest.data(), &length);
  EVP_MD_CTX_free(ctx);
  return to_hex(digest.data(), length);
}

std::string hash_password(std::string_view password) {
  std::array<unsigned char, k_salt_bytes> salt{};
  RAND_bytes(salt.data(), static_cast<int>(salt.size()));
  std::array<unsigned char, k_hash_bytes> hash{};
  PKCS5_PBKDF2_HMAC(password.data(), static_cast<int>(password.size()), salt.data(),
                    static_cast<int>(salt.size()), k_pbkdf2_iterations, EVP_sha256(),
                    static_cast<int>(hash.size()), hash.data());
  return fmt::format("pbkdf2${}${}${}", k_pbkdf2_iterations, to_hex(salt.data(), salt.size()),
                     to_hex(hash.data(), hash.size()));
}

bool verify_password(std::string_view password, std::string_view encoded) {
  const auto parts = [&]() {
    std::vector<std::string> result;
    std::uint64_t start = 0;
    for (std::uint64_t i = 0; i <= encoded.size(); i += 1) {
      if (i == encoded.size() || encoded[i] == '$') {
        result.emplace_back(encoded.substr(static_cast<std::size_t>(start), static_cast<std::size_t>(i - start)));
        start = i + 1;
      }
    }
    return result;
  }();
  if (parts.size() != 4 || parts[0] != "pbkdf2") {
    return false;
  }
  std::int32_t iterations = 0;
  try {
    iterations = std::stoi(parts[1]);
  } catch (...) {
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
  std::array<unsigned char, k_hash_bytes> hash{};
  PKCS5_PBKDF2_HMAC(password.data(), static_cast<int>(password.size()),
                    reinterpret_cast<const unsigned char*>(salt->data()), static_cast<int>(salt->size()), iterations,
                    EVP_sha256(), static_cast<int>(hash.size()), hash.data());
  if (expected->size() != static_cast<std::int64_t>(hash.size())) {
    return false;
  }
  return CRYPTO_memcmp(hash.data(), expected->data(), hash.size()) == 0;
}

} // namespace hyperpix
