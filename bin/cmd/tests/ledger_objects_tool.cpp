#include <cstring>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>

#include "ext_ledger.h"
#include "home.hpp"
#include "ledger_objects.hpp"

namespace {

void ok(int status, const char* operation) {
  if (status != EXT_LEDGER_OK) {
    throw std::runtime_error(std::string(operation) + ": " + ext_ledger_code_name(status));
  }
}

std::string snapshot(ext_ledger_store* store) {
  char* bytes = nullptr;
  std::size_t len = 0;
  ok(ext_ledger_store_snapshot(store, nullptr, "test.example", &bytes, &len), "snapshot");
  std::string result(bytes, len);
  ext_ledger_free(bytes);
  return result;
}

}  // namespace

int main(int argc, char** argv) {
  try {
    if (argc != 2) throw std::runtime_error("expected object database path");
    const std::string home = ext::config_home();
    const ext::PackageStore packages(ext::packages_root(home));
    const ext::Trust trust(home);
    const char schema[] = R"({"namespace":"test.example","version":"1"})";
    const char transaction[] = R"({"namespace":"test.example","vertices":[{"id":"a","kind":"test.example/node","attributes":{"answer":42}}]})";
    {
      ext::LedgerObjectBackend adapter(packages, trust, "sqlite", argv[1]);
      ext_ledger_store* store = nullptr;
      ok(ext_ledger_store_open_backend(nullptr, adapter.backend(), nullptr, &store), "open");
      ok(ext_ledger_store_register(store, nullptr, schema, std::strlen(schema)), "register");
      char* commit = nullptr;
      std::size_t len = 0;
      ok(ext_ledger_store_apply(store, nullptr, transaction, std::strlen(transaction), &commit, &len), "apply");
      ext_ledger_free(commit);
      const std::string got = snapshot(store);
      if (got.find("\"answer\":42") == std::string::npos || got.find("\"cursor\":1") == std::string::npos) {
        throw std::runtime_error("snapshot lost the committed vertex");
      }
      ext_ledger_store_close(store);
    }
    {
      ext::LedgerObjectBackend adapter(packages, trust, "sqlite", argv[1]);
      ext_ledger_store* store = nullptr;
      ok(ext_ledger_store_open_backend(nullptr, adapter.backend(), nullptr, &store), "reopen");
      const std::string got = snapshot(store);
      if (got.find("\"answer\":42") == std::string::npos || got.find("\"cursor\":1") == std::string::npos) {
        throw std::runtime_error("reopen lost the committed vertex");
      }
      char* report = nullptr;
      std::size_t report_len = 0;
      ok(ext_ledger_store_collect(store, nullptr, 0, &report, &report_len), "collect");
      const std::string collection(report, report_len);
      ext_ledger_free(report);
      if (collection.find("\"removed\":") == std::string::npos || snapshot(store) != got) {
        throw std::runtime_error("collection changed the committed graph");
      }
      ext_ledger_store_close(store);
    }
    std::cout << "ok: SQLite addon persists and collects a ledger graph across sessions\n";
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
