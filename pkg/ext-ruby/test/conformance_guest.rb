# frozen_string_literal: true

# Guest used by the Go conformance suite (pkg/ext-go/engine/plugin/plugintest, TestRubyGuest).
$LOAD_PATH.unshift(File.expand_path("../lib", __dir__))
require "ext_io/guest"

EXT::IO::Guest.serve_stdio(File.join(__dir__, "descriptor.json"), redact_errors: true) do |_contract, operation, payload|
  case operation
  when "wait"
    # sleep can return early (a spurious wakeup or a signal); wait the whole minute.
    until_time = Process.clock_gettime(Process::CLOCK_MONOTONIC) + 60
    while (left = until_time - Process.clock_gettime(Process::CLOCK_MONOTONIC)).positive?
      sleep left
    end
  when "private-error" then raise "secret diagnostic"
  when "public-error" then raise EXT::IO::Guest::RemoteError.new("busy", "try later", retry_after_ms: 10)
  end
  payload
end
