// The command-scope relay: when ext runs inside a host's reviewed scope (EXT_SCOPE_ADDR and
// EXT_SCOPE_TOKEN), it only forwards its arguments and input to the host's local broker and
// prints what comes back. It never loads packages, and the address is never authority: a
// forged endpoint can only supply output to its own caller.
#pragma once

#include "command.hpp"

namespace ext {

// True when the environment asks for the relay.
bool relay_requested();

// Forwards args and standard input. Returns the broker's exit status, or 1 with a message on err.
int run_relay(const Args& args, Streams& io);

}  // namespace ext
