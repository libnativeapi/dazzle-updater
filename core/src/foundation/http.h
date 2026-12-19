#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

// Internal HTTP GET, shared by ReleaseIndexSource (the release index) and Updater (the
// installer). It is not listed in API_HEADERS, so codegen ignores it and it reaches no
// binding.
//
// The platform seam is `HttpClient::Impl`: each src/platform/<os>/http_<os> file defines
// the subclass, the constructor and the destructor, on the platform's own stack
// (NSURLSession on macOS and iOS, WinHTTP on Windows, stub elsewhere for now). See
// ../specs/updater.md ("实现分层").

namespace dazzle_updater {

/**
 * @brief Reports the progress of a transfer and lets the caller cancel it.
 *
 * `received` is the number of body bytes received so far, `total` the size the server
 * announced (0 when it does not announce one). Returning false aborts the transfer, which
 * then fails with the `"cancelled"` error code.
 *
 * Called on the thread that called HttpClient::Get().
 */
using HttpProgress = std::function<bool(int64_t received, int64_t total)>;

/**
 * @brief One HTTP request header name-value pair.
 */
struct HttpHeader {
  std::string name;
  std::string value;
};

/**
 * @brief Per-request options for HttpClient::Get().
 *
 * Headers are deduplicated case-insensitively by name before reaching the platform stack,
 * with later entries overriding earlier ones. This lets higher-level settings such as
 * ReleaseIndexSource::SetAcceptLanguage() override any generic request header with the
 * same name, while leaving other transfers (such as installer downloads) untouched.
 */
struct HttpRequestOptions {
  std::vector<HttpHeader> headers;
  /// When > 0 and destination_path is non-empty, sends `Range: bytes=<resume_from>-` (plus
  /// `If-Range: <if_range>` when non-empty). On HTTP 206 matching `resume_from`, appends to
  /// `destination_path`; on HTTP 200, truncates and rewrites from byte 0.
  int64_t resume_from = 0;
  /// Strong ETag or Last-Modified validator sent as `If-Range` when `resume_from > 0`.
  std::string if_range;
  /// When true, keeps partial bytes flushed to `destination_path` on recoverable network
  /// errors so the caller can resume. Cancelled transfers still remove partial files.
  bool preserve_partial_on_error = false;
};

/**
 * @brief The outcome of one HttpClient::Get().
 */
struct HttpResult {
  bool ok = false;                   ///< true when the transfer finished cleanly with 2xx.
  int status_code = 0;               ///< The HTTP status; 0 when no response arrived.
  std::string body;                  ///< The response body, when the request went to memory.
  std::string error;                 ///< English description when `ok` is false.
  std::string error_code;            ///< "network", "cancelled", "permission", "disk-space" or "unsupported-platform".
  bool resumed = false;              ///< true when HTTP 206 appended from resume_from.
  bool accept_ranges_bytes = false;  ///< true when Accept-Ranges advertises "bytes" (or HTTP 206).
  std::string etag;                  ///< Response ETag header, if present.
  std::string last_modified;         ///< Response Last-Modified header, if present.
  std::string content_range;         ///< Response Content-Range header, if present.
  int64_t content_length = 0;        ///< Response Content-Length header (0 if unknown).
  int64_t total_size = 0;            ///< Complete resource length in bytes (0 if unknown).
  int64_t bytes_transferred = 0;     ///< Bytes received over the network during this request.
  int64_t file_size = 0;             ///< Total bytes in destination_path after this request.
  bool truncated_transfer = false;   ///< true when transfer ended before Content-Length bytes.
};

/**
 * @brief The platform HTTP stack, behind one blocking GET.
 *
 * One process-wide instance. Updater already serializes the actions that use it, so the
 * seam only has to handle one transfer at a time.
 */
class HttpClient {
 public:
  /**
   * @brief Get the singleton instance of HttpClient.
   *
   * @return Reference to the singleton HttpClient instance
   */
  static HttpClient& GetInstance();

  /**
   * @brief GET a URL on the calling thread.
   *
   * Redirects are followed. When `destination_path` is empty the body is returned in
   * HttpResult::body; otherwise it is written to that path, replacing the file, and a
   * partially written file is removed when the transfer fails.
   *
   * @param url The HTTP(S) address to fetch.
   * @param destination_path The file to write the body to, or "" for memory.
   * @param progress Called as the body arrives; may be empty.
   * @param options Optional per-request settings such as custom headers.
   * @return The transfer's outcome; check `ok` before using `body`.
   */
  HttpResult Get(const std::string& url, const std::string& destination_path,
                 const HttpProgress& progress,
                 const HttpRequestOptions& options = HttpRequestOptions());

  // Prevent copying and moving
  HttpClient(const HttpClient&) = delete;
  HttpClient& operator=(const HttpClient&) = delete;
  HttpClient(HttpClient&&) = delete;
  HttpClient& operator=(HttpClient&&) = delete;

  /// The platform seam: each src/platform/<os>/http_<os> file defines the subclass, the
  /// constructor and the destructor.
  class Impl {
   public:
    virtual ~Impl() = default;

    /// One blocking GET. The caller has already validated `url` and normalized `options`.
    virtual HttpResult Get(const std::string& url, const std::string& destination_path,
                           const HttpProgress& progress,
                           const HttpRequestOptions& options) = 0;
  };

 private:
  HttpClient();
  ~HttpClient();

  std::unique_ptr<Impl> pimpl_;
};

/**
 * @brief Whether this build has an HTTP stack behind HttpClient::Get().
 *
 * `system_<os>` reports capabilities from it: a platform whose HTTP implementation the
 * build left out — Linux without libcurl today — can neither check nor download, exactly
 * as if it had no implementation at all. The cross-platform default answers false.
 *
 * @return true when a GET on this platform can reach the network.
 */
bool HttpIsAvailable();

/**
 * @brief Whether `url` is an absolute HTTP or HTTPS address.
 *
 * Sources use it to reject a malformed address before starting a transfer, and to keep
 * the platform stacks away from other schemes (a `file:` URL would let a release index
 * point at local files).
 *
 * @param url The address to check.
 * @return true when it starts with "http://" or "https://" and has a host.
 */
bool IsHttpUrl(const std::string& url);

/**
 * @brief Whether `name` is a valid HTTP header field name (RFC 9110 token).
 */
bool IsValidHttpHeaderName(const std::string& name);

/**
 * @brief Whether `value` is a valid HTTP header field value (printable ASCII, no CR/LF or
 * control characters).
 */
bool IsValidHttpHeaderValue(const std::string& value);

/**
 * @brief Parses an HTTP Content-Range header of the form `bytes <start>-<end>/<total|*>` .
 *
 * Sets `total` to 0 when the server sent `*`. Returns false for malformed or invalid ranges.
 */
bool ParseContentRange(const std::string& header, int64_t* start, int64_t* end, int64_t* total);

/**
 * @brief Whether an `Accept-Ranges` header advertises byte-range support (`bytes`).
 */
bool AcceptRangesHasBytes(const std::string& header);

/**
 * @brief Whether `etag` is a strong ETag suitable for `If-Range` (quoted, not `W/`).
 */
bool IsStrongETag(const std::string& etag);

}  // namespace dazzle_updater
