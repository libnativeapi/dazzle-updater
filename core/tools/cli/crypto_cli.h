#pragma once

#include <cstdint>
#include <string>

namespace dazzle_updater_cli {

enum class KeySourceKind {
  kDefaultEnv,  // DAZZLE_UPDATER_PRIVATE_KEY
  kCustomEnv,   // --key-env <VAR>
  kFile,        // --key-file <PATH>
  kStdin,       // --key-stdin
};

struct KeySourceOptions {
  KeySourceKind kind = KeySourceKind::kDefaultEnv;
  std::string value;  // File path or env var name.
  bool explicitly_set = false;
};

/// Securely wipes a std::string's buffer before clearing it.
void WipeString(std::string* text);

/// RAII wrapper around a sensitive std::string that wipes its contents on destruction.
class SecureString {
 public:
  SecureString() = default;
  ~SecureString();

  SecureString(const SecureString&) = delete;
  SecureString& operator=(const SecureString&) = delete;
  SecureString(SecureString&& other) noexcept;
  SecureString& operator=(SecureString&& other) noexcept;

  std::string& value() { return value_; }
  const std::string& value() const { return value_; }

 private:
  std::string value_;
};

/// Fills `out` with `length` cryptographically secure random bytes from the OS CSPRNG
/// (`/dev/urandom` on POSIX, `BCryptGenRandom` on Windows).
bool GenerateRandomBytes(uint8_t* out, size_t length, std::string* error);

/// Generates an Ed25519 key pair using the OS CSPRNG.
/// `secret_key_b64` receives the 64-byte expanded secret key encoded in Base64.
/// `public_key_b64` receives the 32-byte public key encoded in Base64.
bool GenerateEd25519KeyPair(SecureString* secret_key_b64, std::string* public_key_b64,
                            std::string* error);

/// Loads an Ed25519 private key (32-byte seed or 64-byte expanded secret key, Base64)
/// from the configured CI/non-interactive key source.
/// Error messages NEVER include any portion of the key text.
bool LoadPrivateKey(const KeySourceOptions& source, uint8_t secret_key[64],
                    uint8_t public_key[32], std::string* error);

/// Signs a file with Ed25519 using two streaming 64 KiB passes (O(1) RAM).
/// Produces bit-for-bit identical signatures to Monocypher's `crypto_ed25519_sign`.
bool SignFileStreaming(const uint8_t secret_key[64], const std::string& file_path,
                       std::string* signature_b64, int64_t* file_size_out, std::string* error);

/// Reads a small UTF-8 text file (e.g., public key, signature, JSON, release notes).
bool ReadTextFile(const std::string& path, std::string* content, std::string* error);

/// Writes a private key file safely with `0600` permissions on POSIX.
/// Refuses to overwrite an existing file unless `force` is true.
bool WritePrivateKeyFile(const std::string& path, const std::string& content, bool force,
                         std::string* error);

/// Writes a non-secret output file atomically via a temporary sibling file and rename.
/// Refuses to overwrite an existing file unless `force` is true.
bool WriteFileAtomic(const std::string& path, const std::string& content, bool force,
                     std::string* error);

/// Returns true when `signature_b64` decodes to a 64-byte non-zero Ed25519 signature.
bool IsPlausibleSignature(const std::string& signature_b64);

/// Trims ASCII whitespace from both ends.
std::string TrimAscii(const std::string& text);

}  // namespace dazzle_updater_cli
