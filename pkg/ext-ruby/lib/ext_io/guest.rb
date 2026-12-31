# frozen_string_literal: true

# Guest SDK for ext.io.pc/v1 over bounded JSON lines (standard library only).
#
#   require "ext_io/guest"
#
#   EXT::IO::Guest.serve_stdio("plugin.json") do |contract, operation, payload|
#     raise EXT::IO::Guest::RemoteError.new("busy", "try later", retry_after_ms: 250) if operation == "busy"
#
#     payload
#   end
#
# The module answers +session.hello+ with the descriptor, validates every request the way the Go
# +plugin.ValidateRequest+ does, and calls the handler sequentially. It never writes to standard
# output except protocol frames.

require_relative "guest/version"
require_relative "guest/core"
require_relative "guest/frames"
require_relative "guest/guest"
require_relative "guest/event_streams"
require_relative "guest/capability"
