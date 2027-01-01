#include "crypto_cli.h"
#include "index_ops.h"

#include "ed25519.h"

#include "nlohmann/json.hpp"

extern "C" {
#include "monocypher/monocypher.h"
}

#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace {

using dazzle_updater_cli::AddToIndex;
using dazzle_updater_cli::ExpectedTarget;
using dazzle_updater_cli::GenerateEd25519KeyPair;
using dazzle_updater_cli::IndexAddOptions;
using dazzle_updater_cli::IndexInitOptions;
using dazzle_updater_cli::IndexMergeOptions;
using dazzle_updater_cli::InitIndex;
using dazzle_updater_cli::KeySourceKind;
using dazzle_updater_cli::KeySourceOptions;
using dazzle_updater_cli::LoadPrivateKey;
using dazzle_updater_cli::MergeIndexes;
using dazzle_updater_cli::ParseExpectedTarget;
using dazzle_updater_cli::ReadTextFile;
using dazzle_updater_cli::SecureString;
using dazzle_updater_cli::SignFileStreaming;
using dazzle_updater_cli::TrimAscii;
using dazzle_updater_cli::ValidateAndPreflightIndex;
using dazzle_updater_cli::ValidateOptions;
using dazzle_updater_cli::ValidationReport;
using dazzle_updater_cli::WriteFileAtomic;
using dazzle_updater_cli::WritePrivateKeyFile;

constexpr const char* kCliVersion = "0.0.1";

void PrintMainUsage(std::ostream& out) {
  out << "dazzle-updater " << kCliVersion
      << " - release signing, index generation, and preflight CLI\n\n"
      << "Usage:\n"
      << "  dazzle-updater <command> [options]\n\n"
      << "Commands:\n"
      << "  keygen           Generate an Ed25519 key pair (writes private key with 0600 perms)\n"
      << "  pubkey           Export the Base64 Ed25519 public key from a private key\n"
      << "  sign             Sign a release package file (streaming O(1) RAM)\n"
      << "  verify           Verify a release package file against a public key and signature\n"
      << "  index init       Create an empty schema 1 releases.json file\n"
      << "  index add        Add a release/asset entry (optionally signing a local package)\n"
      << "  index merge      Merge releases/assets from parallel platform build fragments\n"
      << "  index validate   Validate schema, signatures, channels, duplicates, and selection\n"
      << "  preflight        Run strict pre-publish validation and real client selector dry-run\n\n"
      << "Private key injection (never logged or accepted as a CLI value):\n"
      << "  DAZZLE_UPDATER_PRIVATE_KEY   Default environment variable\n"
      << "  --key-env <VAR>              Read Base64 private key from a custom env var\n"
      << "  --key-file <PATH>            Read Base64 private key from a file\n"
      << "  --key-stdin                  Read Base64 private key from stdin\n\n"
      << "Run `dazzle-updater <command> --help` for command-specific options.\n";
}

bool IsDisallowedSecretFlag(const std::string& arg) {
  return arg == "--private-key" || arg == "--secret-key" || arg == "--key" ||
         arg.rfind("--private-key=", 0) == 0 || arg.rfind("--secret-key=", 0) == 0 ||
         arg.rfind("--key=", 0) == 0;
}

bool CheckNoSecretFlags(const std::vector<std::string>& args) {
  for (const std::string& arg : args) {
    if (IsDisallowedSecretFlag(arg)) {
      std::cerr << "error: passing private keys as command-line arguments is disallowed; "
                << "use DAZZLE_UPDATER_PRIVATE_KEY, --key-file <path>, --key-stdin, or "
                << "--key-env <var>\n";
      return false;
    }
  }
  return true;
}

bool MatchFlagValue(const std::vector<std::string>& args, size_t* idx, const std::string& flag,
                    std::string* out, std::string* error) {
  const std::string& cur = args[*idx];
  if (cur == flag) {
    if (*idx + 1 >= args.size()) {
      *error = "option " + flag + " requires a value";
      return false;
    }
    *out = args[*idx + 1];
    *idx += 1;
    return true;
  }
  const std::string prefix = flag + "=";
  if (cur.rfind(prefix, 0) == 0) {
    *out = cur.substr(prefix.size());
    return true;
  }
  return false;
}

bool TryConsumeKeySourceFlag(const std::vector<std::string>& args, size_t* idx,
                             KeySourceOptions* key_source, bool* matched, std::string* error) {
  *matched = false;
  const std::string& cur = args[*idx];
  auto ensure_single = [&]() -> bool {
    if (key_source->explicitly_set) {
      *error = "specify at most one private key source (--key-file, --key-stdin, or --key-env)";
      return false;
    }
    key_source->explicitly_set = true;
    return true;
  };

  if (cur == "--key-stdin") {
    *matched = true;
    if (!ensure_single()) {
      return false;
    }
    key_source->kind = KeySourceKind::kStdin;
    return true;
  }
  std::string val;
  if (cur == "--key-file" || cur.rfind("--key-file=", 0) == 0) {
    *matched = true;
    if (!MatchFlagValue(args, idx, "--key-file", &val, error) || !ensure_single()) {
      return false;
    }
    key_source->kind = KeySourceKind::kFile;
    key_source->value = val;
    return true;
  }
  if (cur == "--key-env" || cur.rfind("--key-env=", 0) == 0) {
    *matched = true;
    if (!MatchFlagValue(args, idx, "--key-env", &val, error) || !ensure_single()) {
      return false;
    }
    key_source->kind = KeySourceKind::kCustomEnv;
    key_source->value = val;
    return true;
  }
  return true;
}

bool ParseInt64Strict(const std::string& text, int64_t* out) {
  if (text.empty()) {
    return false;
  }
  char* end = nullptr;
  errno = 0;
  const long long value = std::strtoll(text.c_str(), &end, 10);
  if (errno != 0 || end == text.c_str() || *end != '\0' || value <= 0) {
    return false;
  }
  *out = static_cast<int64_t>(value);
  return true;
}

int CmdKeygen(const std::vector<std::string>& args) {
  if (!CheckNoSecretFlags(args)) {
    return 2;
  }
  std::string private_out;
  std::string public_out;
  bool force = false;
  bool json_out = false;

  for (size_t i = 0; i < args.size(); ++i) {
    const std::string& arg = args[i];
    std::string err;
    if (arg == "--help" || arg == "-h") {
      std::cout
          << "Usage: dazzle-updater keygen --private-key-out <path> [--public-key-out <path>] "
             "[--force] [--json]\n\n"
          << "Generates an Ed25519 key pair using the OS CSPRNG. The private key is written\n"
          << "to --private-key-out (mode 0600 on POSIX) and is NEVER printed to stdout/stderr.\n";
      return 0;
    }
    if (arg == "--force") {
      force = true;
    } else if (arg == "--json") {
      json_out = true;
    } else if (MatchFlagValue(args, &i, "--private-key-out", &private_out, &err) ||
               MatchFlagValue(args, &i, "-o", &private_out, &err) ||
               MatchFlagValue(args, &i, "--public-key-out", &public_out, &err)) {
      continue;
    } else if (!err.empty()) {
      std::cerr << "error: " << err << "\n";
      return 2;
    } else {
      std::cerr << "error: unknown argument \"" << arg << "\"\n";
      return 2;
    }
  }

  if (private_out.empty()) {
    std::cerr << "error: keygen requires --private-key-out <path> (private keys are never "
                 "printed to stdout)\n";
    return 2;
  }

  SecureString secret_b64;
  std::string public_b64;
  std::string error;
  if (!GenerateEd25519KeyPair(&secret_b64, &public_b64, &error)) {
    std::cerr << "error: " << error << "\n";
    return 1;
  }

  SecureString secret_file_content;
  secret_file_content.value().reserve(secret_b64.value().size() + 1);
  secret_file_content.value().append(secret_b64.value());
  secret_file_content.value().push_back('\n');
  if (!WritePrivateKeyFile(private_out, secret_file_content.value(), force, &error)) {
    std::cerr << "error: " << error << "\n";
    return 1;
  }

  if (!public_out.empty()) {
    if (!WriteFileAtomic(public_out, public_b64 + "\n", force, &error)) {
      std::cerr << "error: " << error << "\n";
      return 1;
    }
  }

  if (json_out) {
    nlohmann::json out = {{"publicKey", public_b64}, {"privateKeyPath", private_out}};
    if (!public_out.empty()) {
      out["publicKeyPath"] = public_out;
    }
    std::cout << out.dump(2) << "\n";
  } else {
    std::cout << public_b64 << "\n";
  }
  return 0;
}

int CmdPubkey(const std::vector<std::string>& args) {
  if (!CheckNoSecretFlags(args)) {
    return 2;
  }
  KeySourceOptions key_source;
  std::string out_path;
  bool force = false;

  for (size_t i = 0; i < args.size(); ++i) {
    const std::string& arg = args[i];
    std::string err;
    if (arg == "--help" || arg == "-h") {
      std::cout << "Usage: dazzle-updater pubkey [--key-file <path> | --key-stdin | --key-env "
                   "<var>] [--out <path>] [--force]\n";
      return 0;
    }
    bool matched_key = false;
    if (!TryConsumeKeySourceFlag(args, &i, &key_source, &matched_key, &err)) {
      std::cerr << "error: " << err << "\n";
      return 2;
    }
    if (matched_key) {
      continue;
    }
    if (arg == "--force") {
      force = true;
    } else if (MatchFlagValue(args, &i, "--out", &out_path, &err)) {
      continue;
    } else if (!err.empty()) {
      std::cerr << "error: " << err << "\n";
      return 2;
    } else {
      std::cerr << "error: unknown argument \"" << arg << "\"\n";
      return 2;
    }
  }

  uint8_t secret_key[64];
  uint8_t public_key[32];
  std::string error;
  const bool loaded = LoadPrivateKey(key_source, secret_key, public_key, &error);
  crypto_wipe(secret_key, sizeof(secret_key));
  if (!loaded) {
    crypto_wipe(public_key, sizeof(public_key));
    std::cerr << "error: " << error << "\n";
    return 1;
  }
  const std::string pub_b64 = dazzle_updater::EncodeBase64(
      std::string(reinterpret_cast<const char*>(public_key), sizeof(public_key)));
  crypto_wipe(public_key, sizeof(public_key));

  if (!out_path.empty()) {
    if (!WriteFileAtomic(out_path, pub_b64 + "\n", force, &error)) {
      std::cerr << "error: " << error << "\n";
      return 1;
    }
  }
  std::cout << pub_b64 << "\n";
  return 0;
}

int CmdSign(const std::vector<std::string>& args) {
  if (!CheckNoSecretFlags(args)) {
    return 2;
  }
  KeySourceOptions key_source;
  std::string file_path;
  std::string out_path;
  bool force = false;
  bool json_out = false;

  for (size_t i = 0; i < args.size(); ++i) {
    const std::string& arg = args[i];
    std::string err;
    if (arg == "--help" || arg == "-h") {
      std::cout << "Usage: dazzle-updater sign <file> [--key-file <path> | --key-stdin | "
                   "--key-env <var>] [--out <path>] [--force] [--json]\n";
      return 0;
    }
    bool matched_key = false;
    if (!TryConsumeKeySourceFlag(args, &i, &key_source, &matched_key, &err)) {
      std::cerr << "error: " << err << "\n";
      return 2;
    }
    if (matched_key) {
      continue;
    }
    if (arg == "--force") {
      force = true;
    } else if (arg == "--json") {
      json_out = true;
    } else if (MatchFlagValue(args, &i, "--file", &file_path, &err) ||
               MatchFlagValue(args, &i, "--out", &out_path, &err)) {
      continue;
    } else if (!err.empty()) {
      std::cerr << "error: " << err << "\n";
      return 2;
    } else if (!arg.empty() && arg[0] != '-' && file_path.empty()) {
      file_path = arg;
    } else {
      std::cerr << "error: unexpected argument \"" << arg << "\"\n";
      return 2;
    }
  }

  if (file_path.empty()) {
    std::cerr << "error: sign requires a package file path\n";
    return 2;
  }

  uint8_t secret_key[64];
  uint8_t public_key[32];
  std::string error;
  if (!LoadPrivateKey(key_source, secret_key, public_key, &error)) {
    crypto_wipe(secret_key, sizeof(secret_key));
    crypto_wipe(public_key, sizeof(public_key));
    std::cerr << "error: " << error << "\n";
    return 1;
  }

  std::string sig_b64;
  int64_t size = 0;
  const bool signed_ok = SignFileStreaming(secret_key, file_path, &sig_b64, &size, &error);
  crypto_wipe(secret_key, sizeof(secret_key));
  crypto_wipe(public_key, sizeof(public_key));
  if (!signed_ok) {
    std::cerr << "error: " << error << "\n";
    return 1;
  }

  if (!out_path.empty()) {
    if (!WriteFileAtomic(out_path, sig_b64 + "\n", force, &error)) {
      std::cerr << "error: " << error << "\n";
      return 1;
    }
  }
  if (json_out) {
    nlohmann::json out = {{"file", file_path}, {"size", size}, {"signature", sig_b64}};
    std::cout << out.dump(2) << "\n";
  } else {
    std::cout << sig_b64 << "\n";
  }
  return 0;
}

int CmdVerify(const std::vector<std::string>& args) {
  if (!CheckNoSecretFlags(args)) {
    return 2;
  }
  std::string file_path;
  std::string public_key;
  std::string public_key_file;
  std::string signature;
  std::string signature_file;

  for (size_t i = 0; i < args.size(); ++i) {
    const std::string& arg = args[i];
    std::string err;
    if (arg == "--help" || arg == "-h") {
      std::cout << "Usage: dazzle-updater verify <file> (--public-key <b64> | --public-key-file "
                   "<path>) (--signature <b64> | --signature-file <path>)\n";
      return 0;
    }
    if (MatchFlagValue(args, &i, "--file", &file_path, &err) ||
        MatchFlagValue(args, &i, "--public-key", &public_key, &err) ||
        MatchFlagValue(args, &i, "--public-key-file", &public_key_file, &err) ||
        MatchFlagValue(args, &i, "--signature", &signature, &err) ||
        MatchFlagValue(args, &i, "--signature-file", &signature_file, &err)) {
      continue;
    } else if (!err.empty()) {
      std::cerr << "error: " << err << "\n";
      return 2;
    } else if (!arg.empty() && arg[0] != '-' && file_path.empty()) {
      file_path = arg;
    } else {
      std::cerr << "error: unexpected argument \"" << arg << "\"\n";
      return 2;
    }
  }

  if (file_path.empty()) {
    std::cerr << "error: verify requires a package file path\n";
    return 2;
  }
  std::string error;
  if (!public_key_file.empty()) {
    if (!public_key.empty()) {
      std::cerr << "error: specify only one of --public-key or --public-key-file\n";
      return 2;
    }
    if (!ReadTextFile(public_key_file, &public_key, &error)) {
      std::cerr << "error: " << error << "\n";
      return 1;
    }
  }
  if (!signature_file.empty()) {
    if (!signature.empty()) {
      std::cerr << "error: specify only one of --signature or --signature-file\n";
      return 2;
    }
    if (!ReadTextFile(signature_file, &signature, &error)) {
      std::cerr << "error: " << error << "\n";
      return 1;
    }
  }
  public_key = TrimAscii(public_key);
  signature = TrimAscii(signature);
  if (public_key.empty() || signature.empty()) {
    std::cerr << "error: verify requires both public key and signature\n";
    return 2;
  }
  if (!dazzle_updater::IsValidPublicKey(public_key)) {
    std::cerr << "error: invalid Ed25519 public key\n";
    return 1;
  }
  if (!dazzle_updater_cli::IsPlausibleSignature(signature)) {
    std::cerr << "error: invalid Ed25519 signature format\n";
    return 1;
  }
  if (!dazzle_updater::VerifyFileSignature(public_key, signature, file_path)) {
    std::cerr << "error: signature verification failed for \"" << file_path << "\"\n";
    return 1;
  }
  std::cout << "verified: " << file_path << "\n";
  return 0;
}

int CmdIndexInit(const std::vector<std::string>& args) {
  IndexInitOptions opts;
  for (size_t i = 0; i < args.size(); ++i) {
    const std::string& arg = args[i];
    std::string err;
    if (arg == "--help" || arg == "-h") {
      std::cout << "Usage: dazzle-updater index init --out <path> [--channel stable|beta|dev] "
                   "[--distribution standalone|appstore|msstore|testflight] [--force]\n";
      return 0;
    }
    if (arg == "--force") {
      opts.force = true;
    } else if (MatchFlagValue(args, &i, "--out", &opts.out_path, &err) ||
               MatchFlagValue(args, &i, "--channel", &opts.channel, &err) ||
               MatchFlagValue(args, &i, "--distribution", &opts.distribution, &err)) {
      continue;
    } else if (!err.empty()) {
      std::cerr << "error: " << err << "\n";
      return 2;
    } else if (!arg.empty() && arg[0] != '-' && opts.out_path.empty()) {
      opts.out_path = arg;
    } else {
      std::cerr << "error: unexpected argument \"" << arg << "\"\n";
      return 2;
    }
  }
  std::string error;
  if (!InitIndex(opts, &error)) {
    std::cerr << "error: " << error << "\n";
    return 1;
  }
  std::cout << "initialized: " << opts.out_path << "\n";
  return 0;
}

int CmdIndexAdd(const std::vector<std::string>& args) {
  if (!CheckNoSecretFlags(args)) {
    return 2;
  }
  IndexAddOptions opts;
  std::string size_str;
  std::string public_key_file;
  std::string signature_file;

  for (size_t i = 0; i < args.size(); ++i) {
    const std::string& arg = args[i];
    std::string err;
    if (arg == "--help" || arg == "-h") {
      std::cout
          << "Usage: dazzle-updater index add [--index <path>] [--out <path>] [--create]\n"
          << "         --version <ver> [--display-version <ver>] [--channel stable|beta|dev]\n"
          << "         [--distribution standalone|appstore|msstore|testflight] [--date <rfc3339>]\n"
          << "         [--release-notes <md> | --release-notes-file <path>] [--release-notes-url "
             "<url>]\n"
          << "         --platform <macos|windows|linux|...> [--arch "
             "<x64|arm64|x86|universal>]\n"
          << "         --format <zip|exe|msi> --url <url> [--file <path>] [--size <bytes>]\n"
          << "         (--sign [--key-file|--key-stdin|--key-env] | --signature <b64> | "
             "--signature-file <path>)\n"
          << "         [--min-os <ver>] [--installer-arguments <args>] [--replace-asset]\n";
      return 0;
    }
    bool matched_key = false;
    if (!TryConsumeKeySourceFlag(args, &i, &opts.key_source, &matched_key, &err)) {
      std::cerr << "error: " << err << "\n";
      return 2;
    }
    if (matched_key) {
      continue;
    }
    if (arg == "--create") {
      opts.create_if_missing = true;
    } else if (arg == "--sign") {
      opts.sign = true;
    } else if (arg == "--replace-asset") {
      opts.replace_asset = true;
    } else if (arg == "--allow-prerelease-in-stable") {
      opts.allow_prerelease_in_stable = true;
    } else if (arg == "--require-https") {
      opts.require_https = true;
    } else if (MatchFlagValue(args, &i, "--index", &opts.index_path, &err) ||
               MatchFlagValue(args, &i, "--out", &opts.out_path, &err) ||
               MatchFlagValue(args, &i, "--default-channel", &opts.default_channel, &err) ||
               MatchFlagValue(args, &i, "--default-distribution", &opts.default_distribution,
                              &err) ||
               MatchFlagValue(args, &i, "--version", &opts.version, &err) ||
               MatchFlagValue(args, &i, "--display-version", &opts.display_version, &err) ||
               MatchFlagValue(args, &i, "--channel", &opts.channel, &err) ||
               MatchFlagValue(args, &i, "--distribution", &opts.distribution, &err) ||
               MatchFlagValue(args, &i, "--date", &opts.date, &err) ||
               MatchFlagValue(args, &i, "--release-notes", &opts.release_notes, &err) ||
               MatchFlagValue(args, &i, "--release-notes-file", &opts.release_notes_file, &err) ||
               MatchFlagValue(args, &i, "--release-notes-url", &opts.release_notes_url, &err) ||
               MatchFlagValue(args, &i, "--store-app-id", &opts.store_app_id, &err) ||
               MatchFlagValue(args, &i, "--store-url", &opts.store_url, &err) ||
               MatchFlagValue(args, &i, "--platform", &opts.platform, &err) ||
               MatchFlagValue(args, &i, "--arch", &opts.arch, &err) ||
               MatchFlagValue(args, &i, "--format", &opts.format, &err) ||
               MatchFlagValue(args, &i, "--url", &opts.url, &err) ||
               MatchFlagValue(args, &i, "--file", &opts.file_path, &err) ||
               MatchFlagValue(args, &i, "--size", &size_str, &err) ||
               MatchFlagValue(args, &i, "--signature", &opts.signature, &err) ||
               MatchFlagValue(args, &i, "--signature-file", &signature_file, &err) ||
               MatchFlagValue(args, &i, "--public-key", &opts.public_key, &err) ||
               MatchFlagValue(args, &i, "--public-key-file", &public_key_file, &err) ||
               MatchFlagValue(args, &i, "--min-os", &opts.minimum_system_version, &err) ||
               MatchFlagValue(args, &i, "--minimum-system-version", &opts.minimum_system_version,
                              &err) ||
               MatchFlagValue(args, &i, "--installer-arguments", &opts.installer_arguments, &err)) {
      continue;
    } else if (!err.empty()) {
      std::cerr << "error: " << err << "\n";
      return 2;
    } else {
      std::cerr << "error: unexpected argument \"" << arg << "\"\n";
      return 2;
    }
  }

  std::string error;
  if (!size_str.empty()) {
    if (!ParseInt64Strict(size_str, &opts.size)) {
      std::cerr << "error: --size must be a positive integer\n";
      return 2;
    }
    opts.has_size = true;
  }
  if (!signature_file.empty()) {
    if (!opts.signature.empty()) {
      std::cerr << "error: specify only one of --signature or --signature-file\n";
      return 2;
    }
    if (!ReadTextFile(signature_file, &opts.signature, &error)) {
      std::cerr << "error: " << error << "\n";
      return 1;
    }
  }
  if (!public_key_file.empty()) {
    if (!opts.public_key.empty()) {
      std::cerr << "error: specify only one of --public-key or --public-key-file\n";
      return 2;
    }
    if (!ReadTextFile(public_key_file, &opts.public_key, &error)) {
      std::cerr << "error: " << error << "\n";
      return 1;
    }
    opts.public_key = TrimAscii(opts.public_key);
  }

  std::string summary;
  if (!AddToIndex(opts, &summary, &error)) {
    std::cerr << "error: " << error << "\n";
    return 1;
  }
  std::cout << summary << "\n";
  return 0;
}

int CmdIndexMerge(const std::vector<std::string>& args) {
  IndexMergeOptions opts;
  for (size_t i = 0; i < args.size(); ++i) {
    const std::string& arg = args[i];
    std::string err;
    std::string input_val;
    if (arg == "--help" || arg == "-h") {
      std::cout << "Usage: dazzle-updater index merge --out <path> [--channel <ch>] "
                   "[--distribution <dist>] [--allow-replace] <input1.json> [input2.json ...]\n";
      return 0;
    }
    if (arg == "--allow-replace") {
      opts.allow_replace = true;
    } else if (arg == "--allow-prerelease-in-stable") {
      opts.allow_prerelease_in_stable = true;
    } else if (MatchFlagValue(args, &i, "--out", &opts.out_path, &err) ||
               MatchFlagValue(args, &i, "--channel", &opts.default_channel, &err) ||
               MatchFlagValue(args, &i, "--distribution", &opts.default_distribution, &err)) {
      continue;
    } else if (MatchFlagValue(args, &i, "--input", &input_val, &err)) {
      opts.input_paths.push_back(input_val);
    } else if (!err.empty()) {
      std::cerr << "error: " << err << "\n";
      return 2;
    } else if (!arg.empty() && arg[0] != '-') {
      opts.input_paths.push_back(arg);
    } else {
      std::cerr << "error: unexpected argument \"" << arg << "\"\n";
      return 2;
    }
  }

  int releases = 0;
  int assets = 0;
  std::string error;
  if (!MergeIndexes(opts, &releases, &assets, &error)) {
    std::cerr << "error: " << error << "\n";
    return 1;
  }
  std::cout << "merged " << opts.input_paths.size() << " files -> " << opts.out_path << " ("
            << releases << " releases, " << assets << " assets)\n";
  return 0;
}

int CmdValidateOrPreflight(const std::vector<std::string>& args, bool strict_preflight) {
  if (!CheckNoSecretFlags(args)) {
    return 2;
  }
  ValidateOptions opts;
  opts.strict_preflight = strict_preflight;
  std::string public_key_file;
  std::vector<std::string> raw_expects;
  bool expect_desktop = false;
  bool json_out = false;
  bool channel_explicitly_set = false;

  for (size_t i = 0; i < args.size(); ++i) {
    const std::string& arg = args[i];
    std::string err;
    std::string val;
    if (arg == "--help" || arg == "-h") {
      std::cout << "Usage: dazzle-updater " << (strict_preflight ? "preflight" : "index validate")
                << " <releases.json> [options]\n\n"
                << "Options:\n"
                << "  --index <path>              Path to releases.json\n"
                << "  --public-key <b64>          Ed25519 public key (Base64)\n"
                << "  --public-key-file <path>    File containing Ed25519 public key\n"
                << "  --assets-dir <dir>          Directory of local packages to verify signatures\n"
                << "  --asset-file <k>=<path>     Map <platform>/<arch> or filename to local file\n"
                << "  --verify-version <ver>      Scope local file signature checks to one version\n"
                << "  --only-channel <ch>         Reject any release not in this channel\n"
                << "  --require-https             Require https:// on all asset URLs\n"
                << "  --allow-empty               Allow empty releases array (validate only)\n"
                << "  --allow-prerelease-in-stable  Permit prerelease versions in stable channel\n"
                << "  --current-version <ver>     Simulated client version (default: 0.0.0)\n"
                << "  --channel <ch>              Default dry-run query channel (default: stable)\n"
                << "  --distribution <dist>       Default dry-run distribution (default: standalone)\n"
                << "  --system-version <ver>      Default dry-run OS version\n"
                << "  --expect <target[,...]>     Required client target, e.g. macos/arm64,windows/x64\n"
                << "  --expect-desktop            Shortcut for macos/arm64,macos/x64,windows/x64,linux/x64\n"
                << "  --expect-version <ver>      Assert every target selects this exact version\n"
                << "  --json                      Emit JSON report\n";
      return 0;
    }
    if (arg == "--allow-empty") {
      opts.allow_empty = true;
    } else if (arg == "--allow-prerelease-in-stable") {
      opts.allow_prerelease_in_stable = true;
    } else if (arg == "--require-https") {
      opts.require_https = true;
    } else if (arg == "--expect-desktop") {
      expect_desktop = true;
    } else if (arg == "--json") {
      json_out = true;
    } else if (MatchFlagValue(args, &i, "--channel", &opts.default_channel, &err)) {
      channel_explicitly_set = true;
    } else if (MatchFlagValue(args, &i, "--index", &opts.index_path, &err) ||
               MatchFlagValue(args, &i, "--public-key", &opts.public_key, &err) ||
               MatchFlagValue(args, &i, "--public-key-file", &public_key_file, &err) ||
               MatchFlagValue(args, &i, "--assets-dir", &opts.assets_dir, &err) ||
               MatchFlagValue(args, &i, "--verify-version", &opts.verify_version, &err) ||
               MatchFlagValue(args, &i, "--only-channel", &opts.only_channel, &err) ||
               MatchFlagValue(args, &i, "--current-version", &opts.current_version, &err) ||
               MatchFlagValue(args, &i, "--distribution", &opts.default_distribution, &err) ||
               MatchFlagValue(args, &i, "--system-version", &opts.default_system_version, &err) ||
               MatchFlagValue(args, &i, "--expect-version", &opts.expect_version, &err)) {
      continue;
    } else if (MatchFlagValue(args, &i, "--expect", &val, &err)) {
      size_t pos = 0;
      while (true) {
        const size_t comma = val.find(',', pos);
        const std::string item =
            comma == std::string::npos ? val.substr(pos) : val.substr(pos, comma - pos);
        if (!TrimAscii(item).empty()) {
          raw_expects.push_back(item);
        }
        if (comma == std::string::npos) {
          break;
        }
        pos = comma + 1;
      }
    } else if (MatchFlagValue(args, &i, "--asset-file", &val, &err)) {
      const size_t eq = val.find('=');
      if (eq == std::string::npos || eq == 0 || eq + 1 >= val.size()) {
        std::cerr << "error: --asset-file must be <selector>=<path>\n";
        return 2;
      }
      opts.asset_files[val.substr(0, eq)] = val.substr(eq + 1);
    } else if (!err.empty()) {
      std::cerr << "error: " << err << "\n";
      return 2;
    } else if (!arg.empty() && arg[0] != '-' && opts.index_path.empty()) {
      opts.index_path = arg;
    } else {
      std::cerr << "error: unexpected argument \"" << arg << "\"\n";
      return 2;
    }
  }

  if (expect_desktop) {
    raw_expects.push_back("macos/arm64");
    raw_expects.push_back("macos/x64");
    raw_expects.push_back("windows/x64");
    raw_expects.push_back("linux/x64");
  }

  if (opts.index_path.empty()) {
    std::cerr << "error: release index path is required\n";
    return 2;
  }

  std::string error;
  if (!public_key_file.empty()) {
    if (!opts.public_key.empty()) {
      std::cerr << "error: specify only one of --public-key or --public-key-file\n";
      return 2;
    }
    if (!ReadTextFile(public_key_file, &opts.public_key, &error)) {
      std::cerr << "error: " << error << "\n";
      return 1;
    }
  }
  opts.public_key = TrimAscii(opts.public_key);

  if (!opts.only_channel.empty() && !channel_explicitly_set) {
    opts.default_channel = opts.only_channel;
  }

  for (const std::string& raw : raw_expects) {
    ExpectedTarget target;
    if (!ParseExpectedTarget(raw, opts.default_channel, opts.default_distribution,
                             opts.default_system_version, &target, &error)) {
      std::cerr << "error: " << error << "\n";
      return 2;
    }
    opts.expected_targets.push_back(std::move(target));
  }

  const ValidationReport report = ValidateAndPreflightIndex(opts);
  if (json_out) {
    nlohmann::json selections = nlohmann::json::array();
    for (const auto& s : report.selections) {
      nlohmann::json item = {
          {"target", s.target},
          {"channel", s.channel},
          {"distribution", s.distribution},
          {"passed", s.passed},
      };
      if (!s.system_version.empty()) {
        item["systemVersion"] = s.system_version;
      }
      if (s.passed) {
        item["selectedVersion"] = s.selected_version;
        item["action"] = s.action;
        if (!s.format.empty()) {
          item["format"] = s.format;
        }
        if (!s.download_url.empty()) {
          item["downloadUrl"] = s.download_url;
        }
        if (!s.store_url.empty()) {
          item["storeUrl"] = s.store_url;
        }
      } else {
        item["errorCode"] = s.error_code;
        item["error"] = s.error;
      }
      selections.push_back(std::move(item));
    }
    nlohmann::json out = {
        {"ok", report.ok},
        {"releases", report.release_count},
        {"assets", report.asset_count},
        {"verifiedAssets", report.verified_asset_count},
        {"selections", std::move(selections)},
        {"errors", report.errors},
    };
    std::cout << out.dump(2) << "\n";
  } else {
    for (const auto& s : report.selections) {
      if (s.passed) {
        std::cout << "[PASS] " << s.target << " (" << s.channel << "/" << s.distribution
                  << (s.system_version.empty() ? "" : " @" + s.system_version) << ") -> "
                  << s.selected_version << " (" << s.action;
        if (!s.format.empty()) {
          std::cout << ", " << s.format;
        }
        if (!s.download_url.empty()) {
          std::cout << ", " << s.download_url;
        }
        std::cout << ")\n";
      } else {
        std::cout << "[FAIL] " << s.target << " (" << s.channel << "/" << s.distribution
                  << (s.system_version.empty() ? "" : " @" + s.system_version) << ") -> ["
                  << s.error_code << "] " << s.error << "\n";
      }
    }
    for (const std::string& e : report.errors) {
      std::cerr << "error: " << e << "\n";
    }
    if (report.ok) {
      std::cout << "OK: " << report.release_count << " releases, " << report.asset_count
                << " assets";
      if (report.verified_asset_count > 0) {
        std::cout << ", " << report.verified_asset_count << " signatures verified";
      }
      std::cout << ", " << report.selections.size() << " selector checks passed\n";
    }
  }
  return report.ok ? 0 : 1;
}

int CmdIndex(const std::vector<std::string>& args) {
  if (args.empty() || args[0] == "--help" || args[0] == "-h") {
    std::cout << "Usage: dazzle-updater index <init|add|merge|validate> [options]\n";
    return args.empty() ? 2 : 0;
  }
  const std::string& sub = args[0];
  std::vector<std::string> rest(args.begin() + 1, args.end());
  if (sub == "init") {
    return CmdIndexInit(rest);
  }
  if (sub == "add") {
    return CmdIndexAdd(rest);
  }
  if (sub == "merge") {
    return CmdIndexMerge(rest);
  }
  if (sub == "validate") {
    return CmdValidateOrPreflight(rest, false);
  }
  std::cerr << "error: unknown index subcommand \"" << sub
            << "\" (expected init, add, merge, or validate)\n";
  return 2;
}

}  // namespace

int main(int argc, char** argv) {
  std::vector<std::string> args(argv + 1, argv + argc);
  if (args.empty()) {
    PrintMainUsage(std::cerr);
    return 2;
  }
  const std::string& cmd = args[0];
  if (cmd == "--help" || cmd == "-h" || cmd == "help") {
    PrintMainUsage(std::cout);
    return 0;
  }
  if (cmd == "--version" || cmd == "-V") {
    std::cout << "dazzle-updater " << kCliVersion << "\n";
    return 0;
  }

  std::vector<std::string> rest(args.begin() + 1, args.end());
  if (cmd == "keygen") {
    return CmdKeygen(rest);
  }
  if (cmd == "pubkey") {
    return CmdPubkey(rest);
  }
  if (cmd == "sign") {
    return CmdSign(rest);
  }
  if (cmd == "verify") {
    return CmdVerify(rest);
  }
  if (cmd == "index") {
    return CmdIndex(rest);
  }
  if (cmd == "preflight") {
    return CmdValidateOrPreflight(rest, true);
  }

  std::cerr << "error: unknown command \"" << cmd << "\"\n";
  PrintMainUsage(std::cerr);
  return 2;
}
