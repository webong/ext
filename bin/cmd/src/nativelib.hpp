// Finding the C libraries ext hands to the programs it starts (lib/pledge, lib/ledger and
// lib/agenda), and bringing them in when they are missing. A library is resolved, in order, from:
//  1. its environment variable (EXT_PLEDGE_LIBRARY, EXT_LEDGER_LIBRARY, EXT_AGENDA_LIBRARY),
//     which is final;
//  2. for the ledger and Agenda, the directory of EXT_PLEDGE_LIBRARY;
//  3. ext-lib beside the executable, as the release bundle lays it out;
//  4. the release its citation pins (embedded when ext was configured): a verified copy in the
//     user cache, else a download, unless EXT_OFFLINE is set.
#pragma once

#include <map>
#include <optional>
#include <string>

#include "download.hpp"

namespace ext {

struct NativeLib {
  const char* name;  // its C prefix and citation name, such as ext_pledge
  const char* env;   // the variable that names its path
  const char* base;  // its file name without the platform's prefix and suffix
};

inline constexpr NativeLib kPluginLib{"ext_pledge", "EXT_PLEDGE_LIBRARY", "ext_pledge_host"};
inline constexpr NativeLib kLedgerLib{"ext_ledger", "EXT_LEDGER_LIBRARY", "ext_ledger"};
inline constexpr NativeLib kAgendaLib{"ext_agenda", "EXT_AGENDA_LIBRARY", "ext_agenda"};

// The library's file name on os ("darwin", "linux", "windows"), as ext-lib holds it.
std::string native_library_file(const NativeLib& lib, const std::string& os);

// The citations embedded in this build, by library name (each the text of its document).
const std::map<std::string, std::string>& embedded_citations();

// The path of the library, or nullopt (with `why` set when it could not be brought in). The result
// is kept for the life of the process. `downloads` are for tests that serve from a local origin.
std::optional<std::string> resolve_native_library(const NativeLib& lib, std::string* why = nullptr,
                                                  const DownloadOptions& downloads = {});

// Forgets what was resolved (tests).
void reset_native_libraries();

}  // namespace ext
