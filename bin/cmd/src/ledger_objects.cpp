#include "ledger_objects.hpp"

#include <cstdlib>
#include <cstring>
#include <limits>
#include <stdexcept>

#include "plan.hpp"

namespace ext {

namespace {

constexpr std::size_t kMaxObject = 16u << 20;
constexpr int kCallTimeoutMs = 30000;
constexpr char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

Json contract_ref() {
  Json ref = Json::object();
  ref.set("name", "ext.ledger.objects").set("version", "v1");
  return ref;
}

std::string hex_of(const uint8_t hash[32]) {
  static constexpr char digits[] = "0123456789abcdef";
  std::string result(64, '0');
  for (std::size_t i = 0; i < 32; ++i) {
    result[i * 2] = digits[hash[i] >> 4];
    result[i * 2 + 1] = digits[hash[i] & 15];
  }
  return result;
}

bool raw_of(const std::string& hex, uint8_t out[32]) {
  if (hex.size() != 64) return false;
  for (std::size_t i = 0; i < 32; ++i) {
    auto digit = [](char c) -> int { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; };
    const int hi = digit(hex[i * 2]), lo = digit(hex[i * 2 + 1]);
    if (hi < 0 || lo < 0) return false;
    out[i] = static_cast<uint8_t>((hi << 4) | lo);
  }
  return true;
}

std::string encode(const uint8_t* bytes, std::size_t len) {
  std::string result;
  result.reserve(((len + 2) / 3) * 4);
  std::size_t i = 0;
  for (; i + 2 < len; i += 3) {
    const unsigned n = (static_cast<unsigned>(bytes[i]) << 16) | (static_cast<unsigned>(bytes[i + 1]) << 8) | bytes[i + 2];
    result.push_back(kAlphabet[n >> 18]);
    result.push_back(kAlphabet[(n >> 12) & 63]);
    result.push_back(kAlphabet[(n >> 6) & 63]);
    result.push_back(kAlphabet[n & 63]);
  }
  if (i < len) {
    const unsigned n = (static_cast<unsigned>(bytes[i]) << 16) |
                       (i + 1 < len ? static_cast<unsigned>(bytes[i + 1]) << 8 : 0);
    result.push_back(kAlphabet[n >> 18]);
    result.push_back(kAlphabet[(n >> 12) & 63]);
    result.push_back(i + 1 < len ? kAlphabet[(n >> 6) & 63] : '=');
    result.push_back('=');
  }
  return result;
}

bool decode(const std::string& value, std::string* bytes) {
  if (value.size() % 4 || value.size() > ((kMaxObject + 2) / 3) * 4) return false;
  bytes->clear();
  bytes->reserve(value.size() / 4 * 3);
  for (std::size_t i = 0; i < value.size(); i += 4) {
    unsigned n = 0;
    int padding = 0;
    for (std::size_t j = 0; j < 4; ++j) {
      const char c = value[i + j];
      if (c == '=') {
        if (i + 4 != value.size() || j < 2) return false;
        ++padding;
        n <<= 6;
      } else {
        if (padding) return false;
        const char* p = std::strchr(kAlphabet, c);
        if (!p || c == '\0') return false;
        n = (n << 6) | static_cast<unsigned>(p - kAlphabet);
      }
    }
    if (padding == 1 && (n & 0xffu) != 0) return false;
    if (padding == 2 && (n & 0xffffu) != 0) return false;
    bytes->push_back(static_cast<char>(n >> 16));
    if (padding < 2) bytes->push_back(static_cast<char>((n >> 8) & 0xffu));
    if (padding == 0) bytes->push_back(static_cast<char>(n & 0xffu));
  }
  return bytes->size() <= kMaxObject;
}

int code_of(const std::string& name) {
  for (int code = EXT_LEDGER_INVALID; code <= EXT_LEDGER_IO; ++code) {
    if (name == ext_ledger_code_name(code)) return code;
  }
  return EXT_LEDGER_IO;
}

Json request_for(const std::string& store) {
  Json request = Json::object();
  request.set("store", store);
  return request;
}

}  // namespace

LedgerObjectBackend::LedgerObjectBackend(const PackageStore& packages, const Trust& trust,
                                         const std::string& provider, std::string store)
    : store_(std::move(store)) {
  const Installed selected = packages.load(provider);
  if (!selected.supports("ext.ledger.objects", "v1")) {
    throw std::runtime_error("package does not serve ext.ledger.objects/v1");
  }
  check_invocation(packages, provider, {});
  GraphOptions options;
  options.root_id = provider;
  options.contract = contract_ref();
  options.timeout_ms = kCallTimeoutMs;
  options.review = [&](const Json& manifest) -> std::string {
    Installed installed;
    installed.manifest = manifest;
    if (!trust.trusted_in(packages, installed, kCommandScope)) {
      throw std::runtime_error("required package " + installed.name() + " is not approved");
    }
    return packages.digest(installed.name());
  };
  graph_ = ExecutionGraph::open(packages, options);
  backend_.version = EXT_LEDGER_BACKEND_VERSION;
  backend_.user = this;
  backend_.get = get;
  backend_.release = release;
  backend_.put = put;
  backend_.ref_read = ref_read;
  backend_.ref_cas = ref_cas;
  backend_.each = each;
  backend_.remove = remove;
}

LedgerObjectBackend::~LedgerObjectBackend() {
  if (graph_) graph_->close();
}

int LedgerObjectBackend::invoke(const char* operation, const Json& request, Json* result) {
  Json call = Json::object();
  call.set("contract", contract_ref()).set("operation", operation).set("payload", request);
  Json input = Json::object();
  input.set("call", call).set("timeout_ms", kCallTimeoutMs);
  try {
    std::lock_guard<std::mutex> lock(mu_);
    Json answer = graph_->root().call("call", input);
    if (const Json* error = answer.find("error"); error && !error->is_null()) {
      return code_of((*error)["code"].str());
    }
    *result = answer["payload"];
    return EXT_LEDGER_OK;
  } catch (const EngineError& e) {
    return code_of(e.code);
  } catch (const std::exception&) {
    return EXT_LEDGER_UNAVAILABLE;
  }
}

int LedgerObjectBackend::get(void* user, const uint8_t hash[32], uint8_t** bytes, size_t* len) {
  try {
    auto* self = static_cast<LedgerObjectBackend*>(user);
    Json request = request_for(self->store_);
    request.set("hash", hex_of(hash));
    Json result;
    int rc = self->invoke("get", request, &result);
    if (rc) return rc;
    if (!result["bytes"].is_string()) return EXT_LEDGER_IO;
    std::string decoded;
    if (!decode(result["bytes"].str(), &decoded)) return EXT_LEDGER_IO;
    void* copy = std::malloc(decoded.empty() ? 1 : decoded.size());
    if (!copy) return EXT_LEDGER_UNAVAILABLE;
    if (!decoded.empty()) std::memcpy(copy, decoded.data(), decoded.size());
    *bytes = static_cast<uint8_t*>(copy);
    *len = decoded.size();
    return EXT_LEDGER_OK;
  } catch (const std::exception&) {
    return EXT_LEDGER_UNAVAILABLE;
  }
}

void LedgerObjectBackend::release(void*, uint8_t* bytes) { std::free(bytes); }

int LedgerObjectBackend::put(void* user, const uint8_t hash[32], const uint8_t* bytes, size_t len) {
  try {
    if (len > kMaxObject) return EXT_LEDGER_TOO_LARGE;
    auto* self = static_cast<LedgerObjectBackend*>(user);
    Json request = request_for(self->store_);
    request.set("hash", hex_of(hash)).set("bytes", encode(bytes, len));
    Json result;
    const int rc = self->invoke("put", request, &result);
    return rc ? rc : result.is_object() && result.as_object().empty() ? EXT_LEDGER_OK : EXT_LEDGER_IO;
  } catch (const std::exception&) {
    return EXT_LEDGER_UNAVAILABLE;
  }
}

int LedgerObjectBackend::ref_read(void* user, const char* name, uint8_t out[32]) {
  try {
    auto* self = static_cast<LedgerObjectBackend*>(user);
    Json request = request_for(self->store_);
    request.set("name", name);
    Json result;
    const int rc = self->invoke("ref_read", request, &result);
    return rc ? rc : result["hash"].is_string() && raw_of(result["hash"].str(), out) ? EXT_LEDGER_OK : EXT_LEDGER_IO;
  } catch (const std::exception&) {
    return EXT_LEDGER_UNAVAILABLE;
  }
}

int LedgerObjectBackend::ref_cas(void* user, const char* name, const uint8_t* expected, const uint8_t desired[32]) {
  try {
    auto* self = static_cast<LedgerObjectBackend*>(user);
    Json request = request_for(self->store_);
    request.set("name", name).set("desired", hex_of(desired));
    if (expected) request.set("expected", hex_of(expected));
    Json result;
    const int rc = self->invoke("ref_cas", request, &result);
    return rc ? rc : result.is_object() && result.as_object().empty() ? EXT_LEDGER_OK : EXT_LEDGER_IO;
  } catch (const std::exception&) {
    return EXT_LEDGER_UNAVAILABLE;
  }
}

int LedgerObjectBackend::each(void* user, int (*fn)(void*, const uint8_t hash[32], int64_t stored_unix_ms), void* arg) {
  try {
    auto* self = static_cast<LedgerObjectBackend*>(user);
    std::string after;
    for (;;) {
      Json request = request_for(self->store_);
      request.set("limit", 512);
      if (!after.empty()) request.set("after", after);
      Json result;
      int rc = self->invoke("each", request, &result);
      if (rc) return rc;
      if (!result["objects"].is_array() || !result["more"].is_bool() || result["objects"].as_array().size() > 512) {
        return EXT_LEDGER_IO;
      }
      for (const Json& row : result["objects"].as_array()) {
        uint8_t hash[32];
        const std::string key = row["hash"].str();
        if (!raw_of(key, hash) || key <= after || !row["storedUnixMs"].is_int() || row["storedUnixMs"].as_int() < 0) {
          return EXT_LEDGER_IO;
        }
        after = key;
        rc = fn(arg, hash, row["storedUnixMs"].as_int());
        if (rc) return rc;
      }
      if (!result["more"].as_bool()) return EXT_LEDGER_OK;
      if (result["objects"].as_array().empty()) return EXT_LEDGER_IO;
    }
  } catch (const std::exception&) {
    return EXT_LEDGER_UNAVAILABLE;
  }
}

int LedgerObjectBackend::remove(void* user, const uint8_t hash[32]) {
  try {
    auto* self = static_cast<LedgerObjectBackend*>(user);
    Json request = request_for(self->store_);
    request.set("hash", hex_of(hash));
    Json result;
    const int rc = self->invoke("remove", request, &result);
    return rc ? rc : result.is_object() && result.as_object().empty() ? EXT_LEDGER_OK : EXT_LEDGER_IO;
  } catch (const std::exception&) {
    return EXT_LEDGER_UNAVAILABLE;
  }
}

}  // namespace ext
