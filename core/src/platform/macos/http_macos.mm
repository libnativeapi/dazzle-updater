#include "../../foundation/http.h"

#import <Foundation/Foundation.h>

#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <string>

namespace dazzle_updater {

/// Calls the progress callback, if the caller installed one: an HttpProgress that is
/// empty (the release index fetch) must not be invoked.
bool ReportProgress(const HttpProgress* progress, int64_t received, int64_t total) {
  if (progress == nullptr || !*progress) {
    return true;
  }
  return (*progress)(received, total);
}

std::string HeaderValue(NSHTTPURLResponse* http_response, NSString* name) {
  if (!http_response) {
    return "";
  }
  NSString* value = [http_response valueForHTTPHeaderField:name];
  if (!value) {
    return "";
  }
  const char* utf8 = [value UTF8String];
  return utf8 ? std::string(utf8) : std::string();
}

/// Shared between the calling thread and the NSURLSession delegate callbacks. The
/// delegate runs on the session's own queue, and the caller waits on `condition` until
/// `finished` is set, so the fields are only touched under that condition.
struct HttpTransferState {
  const HttpProgress* progress = nullptr;
  NSCondition* condition = nil;
  std::string destination_path;
  int64_t resume_from = 0;
  bool finished = false;
  bool cancelled = false;
  bool write_failed = false;
  bool disk_full = false;
  bool file_opened = false;
  bool resumed = false;
  bool accept_ranges_bytes = false;
  int status = 0;
  int64_t base_offset = 0;
  int64_t transferred = 0;
  int64_t expected_body_length = 0;
  int64_t total = 0;
  int file = -1;
  NSMutableData* body = nil;
  std::string etag;
  std::string last_modified;
  std::string content_range;
  std::string error;
  std::string error_code;
};

}  // namespace dazzle_updater

@interface DazzleUpdaterHttpDelegate : NSObject <NSURLSessionDataDelegate> {
 @public
  dazzle_updater::HttpTransferState* state;
}
@end

@implementation DazzleUpdaterHttpDelegate

- (void)URLSession:(NSURLSession*)session
                  dataTask:(NSURLSessionDataTask*)task
        didReceiveResponse:(NSURLResponse*)response
         completionHandler:(void (^)(NSURLSessionResponseDisposition))completionHandler {
  NSHTTPURLResponse* http =
      [response isKindOfClass:[NSHTTPURLResponse class]] ? (NSHTTPURLResponse*)response : nil;
  if (http) {
    state->status = (int)[http statusCode];
    state->etag = dazzle_updater::HeaderValue(http, @"ETag");
    state->last_modified = dazzle_updater::HeaderValue(http, @"Last-Modified");
    state->content_range = dazzle_updater::HeaderValue(http, @"Content-Range");
    const std::string accept_ranges = dazzle_updater::HeaderValue(http, @"Accept-Ranges");
    state->accept_ranges_bytes =
        state->status == 206 || dazzle_updater::AcceptRangesHasBytes(accept_ranges);
  }

  const int64_t expected = (int64_t)[response expectedContentLength];
  state->expected_body_length = expected == (int64_t)NSURLResponseUnknownLength ? 0 : expected;

  const bool http_ok = state->status >= 200 && state->status < 300;
  if (!http_ok) {
    // Do not open or touch destination_path on 4xx/5xx (e.g., 416, 404, 503).
    completionHandler(NSURLSessionResponseCancel);
    return;
  }

  state->total = state->expected_body_length;
#ifndef DAZZLE_STORE_ONLY
  if (!state->destination_path.empty()) {
    if (state->status == 206) {
      int64_t cr_start = 0;
      int64_t cr_end = 0;
      int64_t cr_total = 0;
      if (state->resume_from <= 0 ||
          !dazzle_updater::ParseContentRange(state->content_range, &cr_start, &cr_end, &cr_total) ||
          cr_start != state->resume_from) {
        state->error = "server returned HTTP 206 with an incompatible Content-Range";
        state->error_code = "network";
        completionHandler(NSURLSessionResponseCancel);
        return;
      }
      state->file = open(state->destination_path.c_str(), O_WRONLY | O_CREAT, 0644);
      if (state->file < 0 || ftruncate(state->file, (off_t)state->resume_from) != 0 ||
          lseek(state->file, (off_t)state->resume_from, SEEK_SET) != (off_t)state->resume_from) {
        if (state->file >= 0) {
          close(state->file);
          state->file = -1;
        }
        state->write_failed = true;
        completionHandler(NSURLSessionResponseCancel);
        return;
      }
      state->file_opened = true;
      state->resumed = true;
      state->base_offset = state->resume_from;
      state->total = cr_total > 0
                         ? cr_total
                         : (state->expected_body_length > 0
                                ? state->resume_from + state->expected_body_length
                                : 0);
    } else {
      state->file = open(state->destination_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
      if (state->file < 0) {
        state->disk_full = (errno == ENOSPC);
        state->write_failed = true;
        completionHandler(NSURLSessionResponseCancel);
        return;
      }
      state->file_opened = true;
      state->resumed = false;
      state->base_offset = 0;
    }
  }
#endif

  if (!dazzle_updater::ReportProgress(state->progress, state->base_offset, state->total)) {
    state->cancelled = true;
    completionHandler(NSURLSessionResponseCancel);
    return;
  }
  completionHandler(NSURLSessionResponseAllow);
}

- (void)URLSession:(NSURLSession*)session
          dataTask:(NSURLSessionDataTask*)task
    didReceiveData:(NSData*)data {
  const int64_t length = (int64_t)[data length];
#ifndef DAZZLE_STORE_ONLY
  if (state->file >= 0) {
    const char* bytes = (const char*)[data bytes];
    int64_t written = 0;
    while (written < length) {
      const ssize_t count = write(state->file, bytes + written, (size_t)(length - written));
      if (count <= 0) {
        state->disk_full = (errno == ENOSPC);
        state->write_failed = true;
        [task cancel];
        return;
      }
      written += count;
    }
  }
#endif
  if (state->body) {
    [state->body appendData:data];
  }
  state->transferred += length;
  if (!dazzle_updater::ReportProgress(state->progress, state->base_offset + state->transferred,
                                      state->total)) {
    state->cancelled = true;
    [task cancel];
  }
}

- (void)URLSession:(NSURLSession*)session
                    task:(NSURLSessionTask*)task
    didCompleteWithError:(NSError*)error {
  if (error && !state->cancelled && !state->write_failed && state->error.empty()) {
    const bool status_rejected = state->status != 0 && (state->status < 200 || state->status >= 300);
    if (!status_rejected) {
      const char* description = [[error localizedDescription] UTF8String];
      state->error = description ? description : "the transfer failed";
      state->error_code = "network";
    }
  }
  [state->condition lock];
  state->finished = true;
  [state->condition signal];
  [state->condition unlock];
}

@end

namespace dazzle_updater {
namespace {

class MacosHttpImpl final : public HttpClient::Impl {
 public:
  HttpResult Get(const std::string& url, const std::string& destination_path,
                 const HttpProgress& progress, const HttpRequestOptions& options) override {
    HttpResult result;
#ifdef DAZZLE_STORE_ONLY
    if (!destination_path.empty()) {
      result.error = "file transfers are disabled in store builds";
      result.error_code = "unsupported-platform";
      return result;
    }
#endif
    @autoreleasepool {
      HttpTransferState state;
      state.progress = &progress;
      state.condition = [[[NSCondition alloc] init] autorelease];
      state.destination_path = destination_path;
      state.resume_from = options.resume_from;
      state.body = destination_path.empty() ? [NSMutableData data] : nil;

      NSURLSessionConfiguration* configuration =
          [NSURLSessionConfiguration ephemeralSessionConfiguration];
      configuration.timeoutIntervalForRequest = 30;
      configuration.timeoutIntervalForResource = 3600;
      DazzleUpdaterHttpDelegate* delegate = [[[DazzleUpdaterHttpDelegate alloc] init] autorelease];
      delegate->state = &state;
      NSURLSession* session = [NSURLSession sessionWithConfiguration:configuration
                                                            delegate:delegate
                                                       delegateQueue:nil];
      NSMutableURLRequest* request =
          [NSMutableURLRequest requestWithURL:[NSURL URLWithString:
                                                  [NSString stringWithUTF8String:url.c_str()]]];
      // A cached release index or installer would defeat the point of checking.
      [request setCachePolicy:NSURLRequestReloadIgnoringLocalCacheData];
      for (const HttpHeader& header : options.headers) {
        NSString* name = [NSString stringWithUTF8String:header.name.c_str()];
        NSString* value = [NSString stringWithUTF8String:header.value.c_str()];
        if (name && value) {
          // setValue:forHTTPHeaderField: replaces any default header of the same name.
          [request setValue:value forHTTPHeaderField:name];
        }
      }
      NSURLSessionDataTask* task = [session dataTaskWithRequest:request];
      [task resume];

      [state.condition lock];
      while (!state.finished) {
        [state.condition wait];
      }
      [state.condition unlock];
      [session finishTasksAndInvalidate];

#ifndef DAZZLE_STORE_ONLY
      if (state.file >= 0) {
        close(state.file);
        state.file = -1;
      }
#endif

      const bool http_ok = state.status >= 200 && state.status < 300;
      const bool truncated = http_ok && !state.cancelled && !state.write_failed &&
                             state.expected_body_length > 0 &&
                             state.transferred < state.expected_body_length;

      result.status_code = state.status;
      result.resumed = state.resumed;
      result.accept_ranges_bytes = state.accept_ranges_bytes;
      result.etag = state.etag;
      result.last_modified = state.last_modified;
      result.content_range = state.content_range;
      result.content_length = state.expected_body_length;
      result.total_size = state.total;
      result.bytes_transferred = state.transferred;
      result.file_size = state.file_opened ? (state.base_offset + state.transferred) : 0;
      result.truncated_transfer = truncated;
      result.ok = http_ok && !truncated && state.error.empty() && !state.cancelled &&
                  !state.write_failed;

      if (state.cancelled) {
        result.error = "the transfer was cancelled";
        result.error_code = "cancelled";
#ifndef DAZZLE_STORE_ONLY
      } else if (state.disk_full) {
        result.error = "insufficient disk space while writing " + destination_path;
        result.error_code = "disk-space";
      } else if (state.write_failed) {
        result.error = "cannot write the download to " + destination_path;
        result.error_code = "permission";
#endif
      } else if (!state.error.empty()) {
        result.error = state.error;
        result.error_code = state.error_code.empty() ? "network" : state.error_code;
      } else if (truncated) {
        result.error = "the transfer ended early";
        result.error_code = "network";
      } else if (state.status != 0 && !http_ok) {
        result.error = "the server answered with HTTP " + std::to_string(state.status);
        result.error_code = "network";
      }

      if (result.ok && destination_path.empty()) {
        result.body.assign((const char*)[state.body bytes], (size_t)[state.body length]);
      }
#ifndef DAZZLE_STORE_ONLY
      if (!result.ok && !destination_path.empty() && state.file_opened) {
        if (!options.preserve_partial_on_error || state.cancelled) {
          unlink(destination_path.c_str());
          result.file_size = 0;
        }
      }
#endif
    }
    return result;
  }
};

}  // namespace

bool HttpIsAvailable() {
  return true;
}

HttpClient::HttpClient() : pimpl_(std::make_unique<MacosHttpImpl>()) {}

HttpClient::~HttpClient() = default;

}  // namespace dazzle_updater
