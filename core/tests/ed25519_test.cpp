#include "test_support.h"

#include "../src/ed25519.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

extern "C" {
#include "../third_party/monocypher/monocypher-ed25519.h"
}

#if defined(__APPLE__)
#include <mach/mach.h>
#elif defined(__linux__)
#include <unistd.h>
#elif defined(_WIN32)
#include <windows.h>
#include <psapi.h>
#endif

using dazzle_updater::DecodeBase64;
using dazzle_updater::IsValidPublicKey;
using dazzle_updater::VerifySignature;

namespace {

// RFC 8032, section 7.1, test 1: the empty message.
const char* const kPublicKey1 =
    "11qYAYKxCrfVS/7TyWQHOg7hcvPapiMlrwIaaPcHURo=";
const char* const kSignature1 =
    "5VZDAMNgrHKQhuLMgG6CioSHfx645dl02HPgZSJJAVVfuIIVkKM7rMYeOXAc+bRr0lv18FlbviRlUUFDjnoQCw==";

// RFC 8032, section 7.1, test 2: the one-byte message 0x72.
const char* const kPublicKey2 =
    "PUAXw+hDiVqStwqnTRt+vJyYLM8uxJaMwM1V8Sr0Zgw=";
const char* const kSignature2 =
    "kqAJqfDUyrhyDoILX2QlQKKye1QWUD+Ps3YiI+vbadoIWsHkPhWZbkWPNhPQ8R2MOHsurrQwKu6wDSkWErsMAA==";

const char* const kZeroKey =
    "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=";
const char* const kIdentityKey =
    "AQAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=";

}  // namespace

DAZZLE_TEST(base64_decodes_padded_and_unpadded_text) {
  std::string bytes;
  EXPECT_TRUE(DecodeBase64("TWFu", &bytes));
  EXPECT_EQ(bytes, std::string("Man"));
  EXPECT_TRUE(DecodeBase64("TWE=", &bytes));
  EXPECT_EQ(bytes, std::string("Ma"));
  EXPECT_TRUE(DecodeBase64("TWE", &bytes));
  EXPECT_EQ(bytes, std::string("Ma"));
  EXPECT_TRUE(DecodeBase64("TQ==", &bytes));
  EXPECT_EQ(bytes, std::string("M"));
  EXPECT_TRUE(DecodeBase64("", &bytes));
  EXPECT_EQ(bytes, std::string(""));
  EXPECT_TRUE(DecodeBase64(" T W F u ", &bytes));  // Whitespace is ignored.
  EXPECT_EQ(bytes, std::string("Man"));
}

DAZZLE_TEST(base64_rejects_malformed_text) {
  std::string bytes;
  EXPECT_FALSE(DecodeBase64("TWF!", &bytes));
  EXPECT_FALSE(DecodeBase64("TWFu=", &bytes));
  EXPECT_FALSE(DecodeBase64("TWFu==", &bytes));
  EXPECT_FALSE(DecodeBase64("TWFu===", &bytes));
  EXPECT_FALSE(DecodeBase64("T", &bytes));
}

DAZZLE_TEST(public_keys_are_checked) {
  EXPECT_TRUE(IsValidPublicKey(kPublicKey1));
  EXPECT_TRUE(IsValidPublicKey(kPublicKey2));
  EXPECT_FALSE(IsValidPublicKey(""));
  EXPECT_FALSE(IsValidPublicKey("AAAA"));        // Too short for a key.
  EXPECT_FALSE(IsValidPublicKey(kZeroKey));      // The key was never configured.
  EXPECT_FALSE(IsValidPublicKey(kIdentityKey));  // A low-order point.
  EXPECT_FALSE(IsValidPublicKey("not base64!"));
}

DAZZLE_TEST(ed25519_verifies_known_vectors) {
  EXPECT_TRUE(VerifySignature(kPublicKey1, kSignature1, ""));
  EXPECT_TRUE(VerifySignature(kPublicKey2, kSignature2, std::string(1, '\x72')));
}

DAZZLE_TEST(ed25519_rejects_forgeries) {
  // The right signature over the wrong message.
  EXPECT_FALSE(VerifySignature(kPublicKey1, kSignature1, "x"));
  // A tampered signature, still well formed Base64.
  std::string tampered = kSignature2;
  tampered[0] = tampered[0] == 'k' ? 'l' : 'k';
  EXPECT_FALSE(VerifySignature(kPublicKey2, tampered, std::string(1, '\x72')));
  // The right signature checked against another key.
  EXPECT_FALSE(VerifySignature(kPublicKey1, kSignature2, std::string(1, '\x72')));
  // A degenerate key never verifies, even with a real signature.
  EXPECT_FALSE(VerifySignature(kZeroKey, kSignature1, ""));
  EXPECT_FALSE(VerifySignature(kIdentityKey, kSignature1, ""));
  // A truncated signature.
  EXPECT_FALSE(VerifySignature(kPublicKey1, "AAAA", ""));
}

namespace {

int64_t CurrentResidentBytes() {
#if defined(__APPLE__)
  mach_task_basic_info_data_t info = {};
  mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
  if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO,
                reinterpret_cast<task_info_t>(&info), &count) == KERN_SUCCESS) {
    return static_cast<int64_t>(info.resident_size);
  }
  return -1;
#elif defined(__linux__)
  std::ifstream statm("/proc/self/statm");
  long total_pages = 0;
  long rss_pages = 0;
  if (statm >> total_pages >> rss_pages) {
    return static_cast<int64_t>(rss_pages) * static_cast<int64_t>(sysconf(_SC_PAGESIZE));
  }
  return -1;
#elif defined(_WIN32)
  PROCESS_MEMORY_COUNTERS counters = {};
  if (K32GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters))) {
    return static_cast<int64_t>(counters.WorkingSetSize);
  }
  return -1;
#else
  return -1;
#endif
}

// Signs an arbitrary-size file with Ed25519 in two streaming passes (O(1) RAM) so the
// peak-memory test never buffers the large file during setup either.
bool StreamSignFile(const uint8_t secret_key[64], const std::filesystem::path& path,
                    uint8_t signature_out[64]) {
  uint8_t a[64];
  crypto_sha512(a, secret_key, 32);
  a[0] &= 248;
  a[31] &= 127;
  a[31] |= 64;
  const uint8_t* pk = secret_key + 32;

  std::vector<char> chunk(64 * 1024);

  auto hash_with_file = [&](const uint8_t* p1, size_t s1, const uint8_t* p2, size_t s2,
                            uint8_t reduced[32]) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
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
    while (in) {
      in.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
      const std::streamsize got = in.gcount();
      if (got > 0) {
        crypto_sha512_update(&ctx, reinterpret_cast<const uint8_t*>(chunk.data()),
                             static_cast<size_t>(got));
      }
    }
    if (in.bad()) {
      return false;
    }
    uint8_t digest[64];
    crypto_sha512_final(&ctx, digest);
    crypto_eddsa_reduce(reduced, digest);
    return true;
  };

  uint8_t r[32];
  if (!hash_with_file(a + 32, 32, nullptr, 0, r)) {
    return false;
  }
  uint8_t R[32];
  crypto_eddsa_scalarbase(R, r);
  uint8_t h[32];
  if (!hash_with_file(R, 32, pk, 32, h)) {
    return false;
  }
  for (size_t i = 0; i < 32; ++i) {
    signature_out[i] = R[i];
  }
  crypto_eddsa_mul_add(signature_out + 32, h, a, r);
  return true;
}

}  // namespace

DAZZLE_TEST(ed25519_streams_large_file_with_bounded_peak_memory) {
  namespace fs = std::filesystem;
  const fs::path temp_file = fs::temp_directory_path() / "dazzle-large-ed25519-test.bin";
  struct Cleanup {
    fs::path p;
    ~Cleanup() {
      std::error_code ec;
      fs::remove(p, ec);
    }
  } cleanup{temp_file};

  // Write a 32 MiB test file in 64 KiB chunks.
  constexpr int64_t kFileSize = 32 * 1024 * 1024;
  {
    std::vector<char> block(64 * 1024);
    for (size_t i = 0; i < block.size(); ++i) {
      block[i] = static_cast<char>((i * 31 + 7) & 0xFF);
    }
    std::ofstream out(temp_file, std::ios::binary | std::ios::trunc);
    EXPECT_TRUE(static_cast<bool>(out));
    for (int64_t written = 0; written < kFileSize; written += static_cast<int64_t>(block.size())) {
      out.write(block.data(), static_cast<std::streamsize>(block.size()));
    }
    out.flush();
    EXPECT_TRUE(out.good());
  }

  uint8_t seed[32];
  for (size_t i = 0; i < sizeof(seed); ++i) {
    seed[i] = static_cast<uint8_t>(i + 1);
  }
  uint8_t secret_key[64];
  uint8_t public_key[32];
  crypto_ed25519_key_pair(secret_key, public_key, seed);

  uint8_t raw_sig[64];
  EXPECT_TRUE(StreamSignFile(secret_key, temp_file, raw_sig));
  const std::string pub_b64 =
      dazzle_updater::EncodeBase64(std::string(reinterpret_cast<const char*>(public_key), 32));
  const std::string sig_b64 =
      dazzle_updater::EncodeBase64(std::string(reinterpret_cast<const char*>(raw_sig), 64));

  const int64_t rss_before = CurrentResidentBytes();
  std::string sha512;
  int64_t verified_size = 0;
  EXPECT_TRUE(dazzle_updater::VerifyFileSignatureAndHash(pub_b64, sig_b64, temp_file.u8string(),
                                                         &sha512, &verified_size));
  const int64_t rss_after = CurrentResidentBytes();

  EXPECT_EQ(verified_size, kFileSize);
  EXPECT_EQ(sha512.size(), static_cast<size_t>(128));
  if (rss_before > 0 && rss_after > 0) {
    // Streaming 64 KiB verification must keep memory growth far below the 32 MiB file size.
    const int64_t delta = rss_after - rss_before;
    EXPECT_TRUE(delta < 8 * 1024 * 1024);
  }

  // Flip a single byte in the middle of the 32 MiB file -> must reject.
  {
    std::fstream mutate(temp_file, std::ios::binary | std::ios::in | std::ios::out);
    EXPECT_TRUE(static_cast<bool>(mutate));
    mutate.seekp(kFileSize / 2);
    char byte = 0;
    mutate.seekg(kFileSize / 2);
    mutate.read(&byte, 1);
    byte ^= 0x01;
    mutate.seekp(kFileSize / 2);
    mutate.write(&byte, 1);
    mutate.flush();
  }
  EXPECT_FALSE(dazzle_updater::VerifyFileSignature(pub_b64, sig_b64, temp_file.u8string()));
}
