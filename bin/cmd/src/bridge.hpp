// "ext bridge --config <path>": serves one reviewed backend on standard input and
// output as an Ext JSON-line endpoint. The configuration is the embedding application's
// trust policy: the descriptor the backend must announce, the operations it may be asked
// for, and the process to run (pinned by SHA-256). The engine owns the backend's session
// and process; this reads the configuration, speaks the JSON-line frames and relays calls.
//
// Not here: the HashiCorp (gRPC / net-rpc) frontends and backends, which need go-plugin.
// A configuration that selects one is refused with a message saying so.
#pragma once

#include "command.hpp"

namespace ext {

// args are the arguments after "bridge". Standard input and output carry the protocol.
int run_bridge(const Args& args, Streams& io);

}  // namespace ext
