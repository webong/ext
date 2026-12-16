#include "download.hpp"

#include "platform.hpp"

#include <fcntl.h>

#include <cerrno>
#include <cstring>

#include "url.hpp"

#ifdef EXT_HAVE_CURL
#include <curl/curl.h>
#endif

namespace ext {

#ifdef EXT_HAVE_CURL

bool downloads_available() { return true; }

namespace {

struct Sink {
  int fd = -1;
  std::uint64_t written = 0;
  std::uint64_t limit = 0;
  bool too_big = false;
  bool io_error = false;
};

std::size_t write_body(char* data, std::size_t size, std::size_t count, void* user) {
  Sink* sink = static_cast<Sink*>(user);
  std::size_t n = size * count;
  if (sink->written + n > sink->limit) {
    sink->too_big = true;
    return 0;
  }
  for (std::size_t off = 0; off < n;) {
    ssize_t w = write(sink->fd, data + off, n - off);
    if (w < 0) {
      if (errno == EINTR) continue;
      sink->io_error = true;
      return 0;
    }
    off += static_cast<std::size_t>(w);
  }
  sink->written += n;
  return n;
}

struct Global {
  Global() { curl_global_init(CURL_GLOBAL_DEFAULT); }
  ~Global() { curl_global_cleanup(); }
};

}  // namespace

void download(const std::string& url, const std::string& destination, std::uint64_t max_bytes,
              const DownloadOptions& options) {
  static Global global;
  if (destination.empty()) throw DownloadError("download needs a destination");
  if (max_bytes == 0) max_bytes = kMaxArchiveBytes;
  std::optional<Url> parsed = parse_url(url);
  if (!parsed) throw DownloadError("download URL does not parse");
  if (!is_download_url(*parsed)) {
    throw DownloadError("download requires an HTTPS URL without user information or a fragment");
  }
  int fd = open(destination.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
  if (fd < 0) throw DownloadError(destination + ": " + std::strerror(errno));
  Sink sink;
  sink.fd = fd;
  sink.limit = max_bytes;
  auto discard = [&] {
    close(fd);
    unlink(destination.c_str());
  };

  CURL* curl = curl_easy_init();
  if (!curl) {
    discard();
    throw DownloadError("cannot start a download");
  }
  char error[CURL_ERROR_SIZE] = {0};
  curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
  curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, error);
  curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
  curl_easy_setopt(curl, CURLOPT_MAXREDIRS, static_cast<long>(kMaxDownloadRedirects));
#if LIBCURL_VERSION_NUM >= 0x075500
  curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https");
  curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "https");
#else
  curl_easy_setopt(curl, CURLOPT_PROTOCOLS, static_cast<long>(CURLPROTO_HTTPS));
  curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS, static_cast<long>(CURLPROTO_HTTPS));
#endif
  curl_easy_setopt(curl, CURLOPT_MAXFILESIZE_LARGE, static_cast<curl_off_t>(max_bytes));
  curl_easy_setopt(curl, CURLOPT_TIMEOUT, static_cast<long>(options.timeout_seconds));
  curl_easy_setopt(curl, CURLOPT_USERAGENT, "ext");
  if (!options.ca_file.empty()) curl_easy_setopt(curl, CURLOPT_CAINFO, options.ca_file.c_str());
  curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_body);
  curl_easy_setopt(curl, CURLOPT_WRITEDATA, &sink);

  CURLcode rc = curl_easy_perform(curl);
  long status = 0;
  char* effective = nullptr;
  curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
  curl_easy_getinfo(curl, CURLINFO_EFFECTIVE_URL, &effective);
  std::string landed = effective ? effective : "";
  curl_easy_cleanup(curl);

  std::string failure;
  if (sink.too_big || rc == CURLE_FILESIZE_EXCEEDED) failure = "download exceeds size limit";
  else if (sink.io_error) failure = std::string("write ") + destination + ": " + std::strerror(errno);
  else if (rc == CURLE_TOO_MANY_REDIRECTS) failure = "download exceeded " + std::to_string(kMaxDownloadRedirects) + " redirects";
  else if (rc != CURLE_OK) failure = std::string("download: ") + (error[0] ? error : curl_easy_strerror(rc));
  else if (std::optional<Url> end = parse_url(landed); !end || !is_download_url(*end)) {
    failure = "download requires an HTTPS URL without user information or a fragment";
  } else if (status != 200) failure = "download: origin returned HTTP " + std::to_string(status);
  if (!failure.empty()) {
    discard();
    throw DownloadError(failure);
  }
  if (close(fd) != 0) {
    unlink(destination.c_str());
    throw DownloadError(destination + ": " + std::strerror(errno));
  }
}

#else

bool downloads_available() { return false; }

void download(const std::string&, const std::string&, std::uint64_t, const DownloadOptions&) {
  throw DownloadError("this build of ext cannot download: it was built without libcurl (install it and rebuild, or fetch the file yourself)");
}

#endif

}  // namespace ext
