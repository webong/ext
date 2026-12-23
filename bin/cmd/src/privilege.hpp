// Elevated execution for operations that declare "privilege": "elevated".
// Implements Decisions 3, 4, 5, 6 and 9 of docs/adr-privilege.md:
// - Verifies package trust, manifest declaration, per-digest grant, and artifact digest.
// - Writes the intent record to ext.privilege in the ledger BEFORE asking the OS
//   (refusing to run if the intent cannot be committed) and best-effort to the OS log.
// - Escalates through the OS mechanism (sudo -k on a terminal, pkexec on Linux),
//   never reading passwords or caching credentials.
// - Writes the outcome record (including declined OS prompts) to ext.privilege after.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "ledger.hpp"
#include "package.hpp"

namespace ext {

enum class ElevatorKind { None, Sudo, Pkexec };

struct ElevatorChoice {
  ElevatorKind kind = ElevatorKind::None;
  std::string program;  // e.g. "/usr/bin/sudo" or "/usr/bin/pkexec"
  std::string reason;   // "permission" when unavailable
};

// Selects the POSIX elevator according to Decision 3:
// - macOS: sudo when has_tty is true; else None (permission-denied, reason "permission").
// - Linux: pkexec when available, else sudo when has_tty is true; else None.
// - Windows: None here (UAC belongs to pkg/ext-windows).
ElevatorChoice select_posix_elevator(bool has_tty, const std::string& sudo_path = "/usr/bin/sudo",
                                     const std::string& pkexec_path = "/usr/bin/pkexec");

// Builds the narrow elevated command argv for a chosen elevator:
// - sudo:   [program, "-k", "--", executable, args...]
// - pkexec: [program, "--", executable, args...]
std::vector<std::string> build_elevated_argv(const ElevatorChoice& choice, const std::string& executable,
                                             const std::vector<std::string>& args);

// Best-effort OS audit log write (macOS unified logging, Linux syslog/journald).
// Returns true if logged; failure never prevents execution (Decision 9).
bool write_os_privilege_log(const std::string& intent_summary);

struct ElevatedRequest {
  std::string call_id;
  std::string package_id;
  std::string operation;
  std::string artifact_name;  // optional; defaults to first entrypoint's artifact
  std::vector<std::string> arguments;
  std::vector<std::string> env_allowlist;  // "KEY=VALUE" entries allowed for the child
  std::string product = "ext";
  std::string user;  // defaults to current OS user when empty
  int timeout_ms = 300000;
};

struct ElevatedResult {
  std::string result_code;  // "ok", "failed", "declined", "denied", "timeout", "unsupported", "error"
  std::string reason;       // e.g. "permission"
  int exit_status = -1;
  std::int64_t duration_ms = 0;
  std::string stdout_text;
  std::string stderr_text;
  std::string error;
};

// Hook for running the elevated command (supplied by embedded hosts per Decision 6,
// or injected by tests). Default uses the POSIX sudo/pkexec runner.
struct ElevatorExecOutcome {
  std::string result_code;  // "ok", "failed", "declined", "timeout", "error"
  int exit_status = -1;
  std::string stdout_text;
  std::string stderr_text;
};
using ElevatorRunner = std::function<ElevatorExecOutcome(
    const std::string& executable, const std::vector<std::string>& args,
    const std::vector<std::string>& env, int timeout_ms)>;

// Executes one elevated operation with full trust, grant, digest, ledger-intent,
// OS-log, narrow-escalation, and ledger-outcome enforcement.
ElevatedResult run_elevated(const PackageStore& store, const Trust& trust, const Grants& grants,
                            LedgerObject& ledger, const ElevatedRequest& req,
                            ElevatorRunner runner = nullptr);

}  // namespace ext
