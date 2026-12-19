#include "ed25519.h"

#include <stddef.h>
#include <stdint.h>

#include <cctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>

extern "C" {
#include "../third_party/monocypher/monocypher-ed25519.h"
}

namespace dazzle_updater {
namespace {

int DecodeBase64Char(char character) {
  if (character >= 'A' && character <= 'Z') {
    return character - 'A';
  }
  if (character >= 'a' && character <= 'z') {
    return character - 'a' + 26;
  }
  if (character >= '0' && character <= '9') {
    return character - '0' + 52;
  }
  if (character == '+') {
    return 62;
  }
  if (character == '/') {
    return 63;
  }
  return -1;
}

}  // namespace

bool DecodeBase64(const std::string& text, std::string* bytes) {
  std::string clean;
  clean.reserve(text.size());
  for (char character : text) {
    if (!std::isspace(static_cast<unsigned char>(character))) {
      clean.push_back(character);
    }
  }
  size_t padding = 0;
  while (!clean.empty() && clean.back() == '=') {
    clean.pop_back();
    ++padding;
  }
  if (padding > 2 || clean.size() % 4 == 1) {
    return false;
  }
  if (padding > 0 && (clean.size() + padding) % 4 != 0) {
    return false;
  }

  std::string decoded;
  decoded.reserve(clean.size() / 4 * 3 + 3);
  uint32_t buffer = 0;
  int bits = 0;
  for (char character : clean) {
    const int value = DecodeBase64Char(character);
    if (value < 0) {
      return false;
    }
    buffer = (buffer << 6) | static_cast<uint32_t>(value);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      decoded.push_back(static_cast<char>((buffer >> bits) & 0xFF));
    }
  }
  if (bytes != nullptr) {
    *bytes = decoded;
  }
  return true;
}

std::string EncodeBase64(const std::string& bytes) {
  static const char kAlphabet[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string encoded;
  encoded.reserve((bytes.size() + 2) / 3 * 4);
  size_t index = 0;
  while (index + 3 <= bytes.size()) {
    const uint32_t chunk =
        (static_cast<uint32_t>(static_cast<unsigned char>(bytes[index])) << 16) |
        (static_cast<uint32_t>(static_cast<unsigned char>(bytes[index + 1])) << 8) |
        static_cast<uint32_t>(static_cast<unsigned char>(bytes[index + 2]));
    encoded.push_back(kAlphabet[(chunk >> 18) & 0x3F]);
    encoded.push_back(kAlphabet[(chunk >> 12) & 0x3F]);
    encoded.push_back(kAlphabet[(chunk >> 6) & 0x3F]);
    encoded.push_back(kAlphabet[chunk & 0x3F]);
    index += 3;
  }
  const size_t remaining = bytes.size() - index;
  if (remaining == 1) {
    const uint32_t chunk =
        static_cast<uint32_t>(static_cast<unsigned char>(bytes[index])) << 16;
    encoded.push_back(kAlphabet[(chunk >> 18) & 0x3F]);
    encoded.push_back(kAlphabet[(chunk >> 12) & 0x3F]);
    encoded.append("==");
  } else if (remaining == 2) {
    const uint32_t chunk =
        (static_cast<uint32_t>(static_cast<unsigned char>(bytes[index])) << 16) |
        (static_cast<uint32_t>(static_cast<unsigned char>(bytes[index + 1])) << 8);
    encoded.push_back(kAlphabet[(chunk >> 18) & 0x3F]);
    encoded.push_back(kAlphabet[(chunk >> 12) & 0x3F]);
    encoded.push_back(kAlphabet[(chunk >> 6) & 0x3F]);
    encoded.push_back('=');
  }
  return encoded;
}

bool IsValidPublicKey(const std::string& public_key) {
  std::string key;
  if (!DecodeBase64(public_key, &key) || key.size() != 32) {
    return false;
  }
  bool all_zero = true;
  for (char character : key) {
    if (character != '\0') {
      all_zero = false;
      break;
    }
  }
  if (all_zero) {
    return false;
  }
  // The identity point encodes as 0x01 followed by 31 zero bytes.
  if (static_cast<unsigned char>(key[0]) == 0x01) {
    bool rest_zero = true;
    for (size_t index = 1; index < key.size(); ++index) {
      if (key[index] != '\0') {
        rest_zero = false;
        break;
      }
    }
    if (rest_zero) {
      return false;
    }
  }
  return true;
}

bool VerifySignature(const std::string& public_key, const std::string& signature,
                     const std::string& data) {
  std::string key;
  std::string raw_signature;
  if (!DecodeBase64(public_key, &key) || key.size() != 32 || !IsValidPublicKey(public_key)) {
    return false;
  }
  if (!DecodeBase64(signature, &raw_signature) || raw_signature.size() != 64) {
    return false;
  }
  const int result = crypto_ed25519_check(
      reinterpret_cast<const uint8_t*>(raw_signature.data()),
      reinterpret_cast<const uint8_t*>(key.data()),
      reinterpret_cast<const uint8_t*>(data.data()), data.size());
  return result == 0;
}

namespace {

std::string BytesToLowerHex(const uint8_t* bytes, size_t count) {
  static const char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(count * 2);
  for (size_t i = 0; i < count; ++i) {
    out.push_back(kHex[(bytes[i] >> 4) & 0x0F]);
    out.push_back(kHex[bytes[i] & 0x0F]);
  }
  return out;
}

}  // namespace

bool VerifyFileSignatureAndHash(const std::string& public_key, const std::string& signature,
                                const std::string& path, std::string* sha512_hex_out,
                                int64_t* size_out) {
  std::string key;
  std::string raw_signature;
  if (!DecodeBase64(public_key, &key) || key.size() != 32 || !IsValidPublicKey(public_key)) {
    return false;
  }
  if (!DecodeBase64(signature, &raw_signature) || raw_signature.size() != 64) {
    return false;
  }
  std::ifstream file(std::filesystem::u8path(path), std::ios::binary);
  if (!file) {
    return false;
  }

  // Matches crypto_ed25519_check(): H(R || A || M) mod L, then check equation, streamed in
  // 64 KiB chunks so large installers never require buffering the whole file in memory.
  crypto_sha512_ctx sig_ctx;
  crypto_sha512_init(&sig_ctx);
  crypto_sha512_update(&sig_ctx, reinterpret_cast<const uint8_t*>(raw_signature.data()), 32);
  crypto_sha512_update(&sig_ctx, reinterpret_cast<const uint8_t*>(key.data()), 32);

  crypto_sha512_ctx file_ctx;
  if (sha512_hex_out != nullptr) {
    crypto_sha512_init(&file_ctx);
  }

  std::vector<char> buffer(64 * 1024);
  int64_t total = 0;
  while (file) {
    file.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
    const std::streamsize got = file.gcount();
    if (got > 0) {
      const auto* bytes = reinterpret_cast<const uint8_t*>(buffer.data());
      const size_t count = static_cast<size_t>(got);
      crypto_sha512_update(&sig_ctx, bytes, count);
      if (sha512_hex_out != nullptr) {
        crypto_sha512_update(&file_ctx, bytes, count);
      }
      total += static_cast<int64_t>(got);
    }
  }
  if (file.bad()) {
    return false;
  }

  uint8_t sig_hash[64];
  crypto_sha512_final(&sig_ctx, sig_hash);
  uint8_t h_ram[32];
  crypto_eddsa_reduce(h_ram, sig_hash);
  const int check = crypto_eddsa_check_equation(
      reinterpret_cast<const uint8_t*>(raw_signature.data()),
      reinterpret_cast<const uint8_t*>(key.data()), h_ram);
  if (check != 0) {
    return false;
  }

  if (sha512_hex_out != nullptr) {
    uint8_t file_hash[64];
    crypto_sha512_final(&file_ctx, file_hash);
    *sha512_hex_out = BytesToLowerHex(file_hash, sizeof(file_hash));
  }
  if (size_out != nullptr) {
    *size_out = total;
  }
  return true;
}

bool VerifyFileSignature(const std::string& public_key, const std::string& signature,
                         const std::string& path) {
  return VerifyFileSignatureAndHash(public_key, signature, path, nullptr, nullptr);
}

std::string ComputeSha512Hex(const std::string& data) {
  uint8_t digest[64];
  crypto_sha512(digest, reinterpret_cast<const uint8_t*>(data.data()), data.size());
  return BytesToLowerHex(digest, sizeof(digest));
}

bool ComputeFileSha512Hex(const std::string& path, std::string* hex_out, int64_t* size_out) {
  std::ifstream file(std::filesystem::u8path(path), std::ios::binary);
  if (!file) {
    return false;
  }
  crypto_sha512_ctx ctx;
  crypto_sha512_init(&ctx);
  std::vector<char> buffer(64 * 1024);
  int64_t total = 0;
  while (file) {
    file.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
    const std::streamsize got = file.gcount();
    if (got > 0) {
      crypto_sha512_update(&ctx, reinterpret_cast<const uint8_t*>(buffer.data()),
                           static_cast<size_t>(got));
      total += static_cast<int64_t>(got);
    }
  }
  if (file.bad()) {
    return false;
  }
  uint8_t digest[64];
  crypto_sha512_final(&ctx, digest);
  if (hex_out != nullptr) {
    *hex_out = BytesToLowerHex(digest, sizeof(digest));
  }
  if (size_out != nullptr) {
    *size_out = total;
  }
  return true;
}

}  // namespace dazzle_updater
