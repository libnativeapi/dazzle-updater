#include "crypto_cli.h"

#include "ed25519.h"

#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <vector>

extern "C" {
#include "monocypher/monocypher-ed25519.h"
}

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace dazzle_updater_cli {
namespace {

constexpr const char* kDefaultPrivateKeyEnv = "DAZZLE_UPDATER_PRIVATE_KEY";

bool AllZero(const uint8_t* bytes, size_t length) {
  uint8_t acc = 0;
  for (size_t i = 0; i < length; ++i) {
    acc |= bytes[i];
  }
  return acc == 0;
}

bool EnsureParentDirectory(const std::filesystem::path& file_path, std::string* error) {
  const std::filesystem::path parent = file_path.parent_path();
  if (parent.empty()) {
    return true;
  }
  std::error_code ec;
  std::filesystem::create_directories(parent, ec);
  if (ec) {
    *error = "cannot create parent directory \"" + parent.u8string() + "\": " + ec.message();
    return false;
  }
  return true;
}

bool ParsePrivateKeyBase64(const std::string& raw_text, uint8_t secret_key[64],
                           uint8_t public_key[32], std::string* error) {
  std::string trimmed = TrimAscii(raw_text);
  if (trimmed.empty()) {
    *error = "Ed25519 private key is empty";
    return false;
  }

  std::string decoded;
  const bool ok = dazzle_updater::DecodeBase64(trimmed, &decoded);
  WipeString(&trimmed);
  if (!ok) {
    WipeString(&decoded);
    *error = "invalid Ed25519 private key: malformed Base64";
    return false;
  }

  if (decoded.size() == 32) {
    uint8_t seed[32];
    std::memcpy(seed, decoded.data(), 32);
    WipeString(&decoded);
    if (AllZero(seed, sizeof(seed))) {
      crypto_wipe(seed, sizeof(seed));
      *error = "invalid Ed25519 private key: degenerate all-zero seed";
      return false;
    }
    crypto_ed25519_key_pair(secret_key, public_key, seed);
    crypto_wipe(seed, sizeof(seed));
  } else if (decoded.size() == 64) {
    uint8_t seed[32];
    uint8_t provided_pub[32];
    std::memcpy(seed, decoded.data(), 32);
    std::memcpy(provided_pub, decoded.data() + 32, 32);
    WipeString(&decoded);
    if (AllZero(seed, sizeof(seed))) {
      crypto_wipe(seed, sizeof(seed));
      crypto_wipe(provided_pub, sizeof(provided_pub));
      *error = "invalid Ed25519 private key: degenerate all-zero seed";
      return false;
    }
    crypto_ed25519_key_pair(secret_key, public_key, seed);
    crypto_wipe(seed, sizeof(seed));
    const int mismatch = crypto_verify32(public_key, provided_pub);
    crypto_wipe(provided_pub, sizeof(provided_pub));
    if (mismatch != 0) {
      crypto_wipe(secret_key, 64);
      crypto_wipe(public_key, 32);
      *error = "invalid Ed25519 private key: public half does not match seed";
      return false;
    }
  } else {
    WipeString(&decoded);
    *error = "invalid Ed25519 private key: expected Base64 for 32-byte seed or 64-byte secret key";
    return false;
  }

  const std::string pub_b64 =
      dazzle_updater::EncodeBase64(std::string(reinterpret_cast<const char*>(public_key), 32));
  if (!dazzle_updater::IsValidPublicKey(pub_b64)) {
    crypto_wipe(secret_key, 64);
    crypto_wipe(public_key, 32);
    *error = "invalid Ed25519 private key: derived public key is invalid";
    return false;
  }
  return true;
}

}  // namespace

void WipeString(std::string* text) {
  if (text != nullptr && !text->empty()) {
    crypto_wipe(text->data(), text->size());
    text->clear();
  }
}

SecureString::~SecureString() {
  WipeString(&value_);
}

SecureString::SecureString(SecureString&& other) noexcept : value_(std::move(other.value_)) {
  WipeString(&other.value_);
}

SecureString& SecureString::operator=(SecureString&& other) noexcept {
  if (this != &other) {
    WipeString(&value_);
    value_ = std::move(other.value_);
    WipeString(&other.value_);
  }
  return *this;
}

std::string TrimAscii(const std::string& text) {
  size_t begin = 0;
  size_t end = text.size();
  while (begin < end && std::isspace(static_cast<unsigned char>(text[begin]))) {
    ++begin;
  }
  while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1]))) {
    --end;
  }
  return text.substr(begin, end - begin);
}

bool GenerateRandomBytes(uint8_t* out, size_t length, std::string* error) {
  if (length == 0) {
    return true;
  }
#if defined(_WIN32)
  const NTSTATUS status =
      BCryptGenRandom(nullptr, out, static_cast<ULONG>(length), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
  if (status < 0) {
    *error = "BCryptGenRandom failed";
    return false;
  }
  return true;
#else
  const int fd = ::open("/dev/urandom", O_RDONLY);
  if (fd < 0) {
    *error = std::string("cannot open /dev/urandom: ") + std::strerror(errno);
    return false;
  }
  size_t offset = 0;
  while (offset < length) {
    const ssize_t got = ::read(fd, out + offset, length - offset);
    if (got < 0) {
      if (errno == EINTR) {
        continue;
      }
      const int saved = errno;
      ::close(fd);
      *error = std::string("failed reading /dev/urandom: ") + std::strerror(saved);
      return false;
    }
    if (got == 0) {
      ::close(fd);
      *error = "unexpected EOF while reading /dev/urandom";
      return false;
    }
    offset += static_cast<size_t>(got);
  }
  ::close(fd);
  return true;
#endif
}

bool GenerateEd25519KeyPair(SecureString* secret_key_b64, std::string* public_key_b64,
                            std::string* error) {
  uint8_t seed[32];
  if (!GenerateRandomBytes(seed, sizeof(seed), error)) {
    crypto_wipe(seed, sizeof(seed));
    return false;
  }
  if (AllZero(seed, sizeof(seed))) {
    crypto_wipe(seed, sizeof(seed));
    *error = "CSPRNG produced an all-zero seed";
    return false;
  }

  uint8_t secret_key[64];
  uint8_t public_key[32];
  crypto_ed25519_key_pair(secret_key, public_key, seed);
  crypto_wipe(seed, sizeof(seed));

  std::string secret_raw(reinterpret_cast<const char*>(secret_key), sizeof(secret_key));
  secret_key_b64->value() = dazzle_updater::EncodeBase64(secret_raw);
  WipeString(&secret_raw);
  crypto_wipe(secret_key, sizeof(secret_key));

  *public_key_b64 = dazzle_updater::EncodeBase64(
      std::string(reinterpret_cast<const char*>(public_key), sizeof(public_key)));
  crypto_wipe(public_key, sizeof(public_key));

  if (!dazzle_updater::IsValidPublicKey(*public_key_b64)) {
    WipeString(&secret_key_b64->value());
    public_key_b64->clear();
    *error = "generated public key failed validation";
    return false;
  }
  return true;
}

bool LoadPrivateKey(const KeySourceOptions& source, uint8_t secret_key[64],
                    uint8_t public_key[32], std::string* error) {
  SecureString raw;
  switch (source.kind) {
    case KeySourceKind::kDefaultEnv:
    case KeySourceKind::kCustomEnv: {
      const std::string env_name =
          source.kind == KeySourceKind::kCustomEnv && !source.value.empty()
              ? source.value
              : std::string(kDefaultPrivateKeyEnv);
      const char* env_value = std::getenv(env_name.c_str());
      if (env_value == nullptr || env_value[0] == '\0') {
        *error = "private key not provided: set environment variable " + env_name +
                 ", or pass --key-file <path> or --key-stdin";
        return false;
      }
      raw.value().assign(env_value);
      break;
    }
    case KeySourceKind::kFile: {
      if (source.value.empty()) {
        *error = "--key-file requires a path";
        return false;
      }
      std::ifstream file(std::filesystem::u8path(source.value), std::ios::binary);
      if (!file) {
        *error = "cannot open private key file \"" + source.value + "\"";
        return false;
      }
      std::ostringstream buffer;
      buffer << file.rdbuf();
      if (file.bad()) {
        *error = "failed reading private key file \"" + source.value + "\"";
        return false;
      }
      raw.value() = buffer.str();
      break;
    }
    case KeySourceKind::kStdin: {
      std::ostringstream buffer;
      buffer << std::cin.rdbuf();
      if (std::cin.bad()) {
        *error = "failed reading private key from stdin";
        return false;
      }
      raw.value() = buffer.str();
      break;
    }
  }
  return ParsePrivateKeyBase64(raw.value(), secret_key, public_key, error);
}

bool SignFileStreaming(const uint8_t secret_key[64], const std::string& file_path,
                       std::string* signature_b64, int64_t* file_size_out, std::string* error) {
  const std::filesystem::path fs_path = std::filesystem::u8path(file_path);
  std::error_code ec;
  if (!std::filesystem::is_regular_file(fs_path, ec) || ec) {
    *error = "cannot sign \"" + file_path + "\": not a readable regular file";
    return false;
  }

  uint8_t a[64];
  crypto_sha512(a, secret_key, 32);
  a[0] &= 248;
  a[31] &= 127;
  a[31] |= 64;
  const uint8_t* pk = secret_key + 32;

  std::vector<char> chunk(64 * 1024);
  int64_t first_pass_size = 0;

  auto hash_with_file = [&](const uint8_t* p1, size_t s1, const uint8_t* p2, size_t s2,
                            uint8_t reduced[32], int64_t* bytes_read) -> bool {
    std::ifstream in(fs_path, std::ios::binary);
    if (!in) {
      *error = "cannot open \"" + file_path + "\" for signing";
      return false;
    }
    crypto_sha512_ctx ctx;
    crypto_sha512_init(&ctx);
    if (s1 > 0) {
      crypto_sha512_update(&ctx, p1, s1);
    }
    if (s2 > 0) {
      crypto_sha512_update(&ctx, p2, s2);
    }
    int64_t total = 0;
    while (in) {
      in.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
      const std::streamsize got = in.gcount();
      if (got > 0) {
        crypto_sha512_update(&ctx, reinterpret_cast<const uint8_t*>(chunk.data()),
                             static_cast<size_t>(got));
        total += static_cast<int64_t>(got);
      }
    }
    if (in.bad()) {
      *error = "I/O error while reading \"" + file_path + "\"";
      return false;
    }
    uint8_t digest[64];
    crypto_sha512_final(&ctx, digest);
    crypto_eddsa_reduce(reduced, digest);
    crypto_wipe(digest, sizeof(digest));
    if (bytes_read != nullptr) {
      *bytes_read = total;
    }
    return true;
  };

  uint8_t r[32];
  if (!hash_with_file(a + 32, 32, nullptr, 0, r, &first_pass_size)) {
    crypto_wipe(a, sizeof(a));
    crypto_wipe(r, sizeof(r));
    return false;
  }

  uint8_t R[32];
  crypto_eddsa_scalarbase(R, r);

  uint8_t h[32];
  int64_t second_pass_size = 0;
  if (!hash_with_file(R, 32, pk, 32, h, &second_pass_size)) {
    crypto_wipe(a, sizeof(a));
    crypto_wipe(r, sizeof(r));
    return false;
  }

  if (first_pass_size != second_pass_size) {
    crypto_wipe(a, sizeof(a));
    crypto_wipe(r, sizeof(r));
    *error = "file \"" + file_path + "\" changed size while signing";
    return false;
  }

  uint8_t raw_sig[64];
  std::memcpy(raw_sig, R, 32);
  crypto_eddsa_mul_add(raw_sig + 32, h, a, r);

  crypto_wipe(a, sizeof(a));
  crypto_wipe(r, sizeof(r));

  *signature_b64 = dazzle_updater::EncodeBase64(
      std::string(reinterpret_cast<const char*>(raw_sig), sizeof(raw_sig)));
  if (file_size_out != nullptr) {
    *file_size_out = first_pass_size;
  }
  return true;
}

bool ReadTextFile(const std::string& path, std::string* content, std::string* error) {
  std::ifstream file(std::filesystem::u8path(path), std::ios::binary);
  if (!file) {
    *error = "cannot open file \"" + path + "\"";
    return false;
  }
  std::ostringstream buffer;
  buffer << file.rdbuf();
  if (file.bad()) {
    *error = "failed reading file \"" + path + "\"";
    return false;
  }
  *content = buffer.str();
  return true;
}

bool WritePrivateKeyFile(const std::string& path, const std::string& content, bool force,
                         std::string* error) {
  const std::filesystem::path fs_path = std::filesystem::u8path(path);
  if (!EnsureParentDirectory(fs_path, error)) {
    return false;
  }
#if defined(_WIN32)
  const std::wstring wide = fs_path.wstring();
  const DWORD disposition = force ? CREATE_ALWAYS : CREATE_NEW;
  HANDLE handle = CreateFileW(wide.c_str(), GENERIC_WRITE, 0, nullptr, disposition,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    if (!force && GetLastError() == ERROR_FILE_EXISTS) {
      *error = "refusing to overwrite existing private key file \"" + path +
               "\" (pass --force to overwrite)";
    } else {
      *error = "cannot create private key file \"" + path + "\"";
    }
    return false;
  }
  size_t written_total = 0;
  while (written_total < content.size()) {
    DWORD chunk_written = 0;
    const DWORD to_write = static_cast<DWORD>(content.size() - written_total);
    if (!WriteFile(handle, content.data() + written_total, to_write, &chunk_written, nullptr)) {
      CloseHandle(handle);
      *error = "failed writing private key file \"" + path + "\"";
      return false;
    }
    written_total += static_cast<size_t>(chunk_written);
  }
  CloseHandle(handle);
  return true;
#else
  int flags = O_WRONLY | O_CREAT | (force ? O_TRUNC : O_EXCL);
#ifdef O_NOFOLLOW
  flags |= O_NOFOLLOW;
#endif
  const int fd = ::open(path.c_str(), flags, static_cast<mode_t>(0600));
  if (fd < 0) {
    if (!force && errno == EEXIST) {
      *error = "refusing to overwrite existing private key file \"" + path +
               "\" (pass --force to overwrite)";
    } else {
      *error = "cannot open private key file \"" + path + "\": " + std::strerror(errno);
    }
    return false;
  }
  if (::fchmod(fd, static_cast<mode_t>(0600)) != 0) {
    const int saved = errno;
    ::close(fd);
    *error = "cannot set 0600 permissions on \"" + path + "\": " + std::strerror(saved);
    return false;
  }
  size_t written_total = 0;
  while (written_total < content.size()) {
    const ssize_t n = ::write(fd, content.data() + written_total, content.size() - written_total);
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      const int saved = errno;
      ::close(fd);
      *error = "failed writing private key file \"" + path + "\": " + std::strerror(saved);
      return false;
    }
    written_total += static_cast<size_t>(n);
  }
  if (::close(fd) != 0) {
    *error = "failed closing private key file \"" + path + "\": " + std::strerror(errno);
    return false;
  }
  return true;
#endif
}

bool WriteFileAtomic(const std::string& path, const std::string& content, bool force,
                     std::string* error) {
  const std::filesystem::path target = std::filesystem::u8path(path);
  if (!EnsureParentDirectory(target, error)) {
    return false;
  }
  std::error_code ec;
  if (!force && std::filesystem::exists(target, ec)) {
    *error = "refusing to overwrite existing file \"" + path + "\" (pass --force to overwrite)";
    return false;
  }

  uint8_t suffix_bytes[8];
  if (!GenerateRandomBytes(suffix_bytes, sizeof(suffix_bytes), error)) {
    return false;
  }
  static const char kHex[] = "0123456789abcdef";
  std::string suffix;
  suffix.reserve(16);
  for (uint8_t b : suffix_bytes) {
    suffix.push_back(kHex[(b >> 4) & 0x0F]);
    suffix.push_back(kHex[b & 0x0F]);
  }
  const std::filesystem::path temp =
      target.parent_path() / (target.filename().u8string() + ".tmp." + suffix);

  {
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    if (!out) {
      *error = "cannot create temporary file for \"" + path + "\"";
      return false;
    }
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    out.flush();
    if (!out.good()) {
      out.close();
      std::filesystem::remove(temp, ec);
      *error = "failed writing \"" + path + "\"";
      return false;
    }
  }

  std::filesystem::rename(temp, target, ec);
  if (ec) {
#if defined(_WIN32)
    if (force && MoveFileExW(temp.wstring().c_str(), target.wstring().c_str(),
                             MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
      return true;
    }
#endif
    std::error_code cleanup_ec;
    std::filesystem::remove(temp, cleanup_ec);
    *error = "failed moving \"" + temp.u8string() + "\" to \"" + path + "\": " + ec.message();
    return false;
  }
  return true;
}

bool IsPlausibleSignature(const std::string& signature_b64) {
  std::string raw;
  if (!dazzle_updater::DecodeBase64(signature_b64, &raw) || raw.size() != 64) {
    return false;
  }
  return !AllZero(reinterpret_cast<const uint8_t*>(raw.data()), raw.size());
}

}  // namespace dazzle_updater_cli
