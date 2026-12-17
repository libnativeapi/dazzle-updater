#pragma once

#include <mutex>
#include <string>

namespace dazzle_updater {

/**
 * @brief The release index data source.
 *
 * Reads dazzle_updater's own release index: a `releases.json` JSON document at an HTTP(S)
 * address that lists the application's versions and, for each version, the installer of
 * every platform it ships. Updater asks it for the release to offer this machine; the
 * address lives here, not on Updater, which knows no data format.
 *
 * The format is specified in `specs/release-index.md`.
 *
 * Typical usage:
 * @code
 * auto& source = dazzle_updater::ReleaseIndexSource::GetInstance();
 * source.SetUrl("https://example.com/myapp/releases.json");
 * @endcode
 */
class ReleaseIndexSource {
 public:
  /**
   * @brief Get the singleton instance of ReleaseIndexSource.
   *
   * @return Reference to the singleton ReleaseIndexSource instance
   */
  static ReleaseIndexSource& GetInstance();

  /**
   * @brief Set the address of the release index.
   *
   * @param url The HTTP(S) address of a release index, e.g.
   *   "https://example.com/myapp/releases.json"; "" clears it, and a check then fails
   *   with the `"invalid-index"` error code.
   */
  void SetUrl(const std::string& url);

  /**
   * @brief Get the address of the release index.
   *
   * @return The address set with SetUrl(), or "" if none has been set.
   */
  std::string GetUrl() const;

  /**
   * @brief Set the `Accept-Language` header sent when fetching the release index.
   *
   * Lets a localized release-index endpoint return `releaseNotes` and `releaseNotesUrl`
   * in the application's language rather than the operating system's locale. The setting
   * applies only to release-index requests; installer downloads never inherit it.
   *
   * Pass a language tag such as `"zh-Hans"`, `"zh-Hant"` or `"en-US"`. Passing `""` clears
   * the override and restores the platform HTTP stack's default behavior. Values containing
   * line breaks, control characters, or non-ASCII bytes are rejected and leave the current
   * value unchanged.
   *
   * @param accept_language The `Accept-Language` value, or `""` to restore the default.
   */
  void SetAcceptLanguage(const std::string& accept_language);

  /**
   * @brief Get the `Accept-Language` header value configured for index requests.
   *
   * @return The configured language tag, or `""` when using the platform HTTP default.
   */
  std::string GetAcceptLanguage() const;

  // Prevent copying and moving
  ReleaseIndexSource(const ReleaseIndexSource&) = delete;
  ReleaseIndexSource& operator=(const ReleaseIndexSource&) = delete;
  ReleaseIndexSource(ReleaseIndexSource&&) = delete;
  ReleaseIndexSource& operator=(ReleaseIndexSource&&) = delete;

 private:
  ReleaseIndexSource();
  ~ReleaseIndexSource();

  mutable std::mutex mutex_;
  std::string url_;
  std::string accept_language_;
};

}  // namespace dazzle_updater
