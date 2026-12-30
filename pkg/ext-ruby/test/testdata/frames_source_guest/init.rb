# frozen_string_literal: true

# The frames conformance guest (lib/pledge/testdata/v1/frames-descriptor.json) as a ruby-source
# guest: the tree EXT::IO::Host::Engine#source evaluates in the host's process
# (test/test_frames_host.rb). It reports progress and calls its host as test/frames_guest.rb does
# over standard input and output.
require_relative "lib/handler"

operations = %w[stream flood limits split plain call twice idle collect burst].map { |name| { "name" => name } }
operations.first(4).each { |op| op["progress"] = true }
reverse = %w[sign secret empty fail errok errretryok big hold].map { |name| { "name" => name } }
reverse.first["surface"] = "signing"

EXT::IO::Guest::Guest.new(
  {
    "apiVersion" => "ext.io.pc/v1",
    "identity" => { "id" => "ext/frames", "revision" => "fixture-1" },
    "contracts" => [{ "name" => "ext.frames", "version" => "v1", "operations" => operations }],
    "reverse" => [{ "name" => "host.svc", "version" => "v1", "operations" => reverse }]
  },
  ExtSourceFrames.method(:handle),
  redact_errors: true
)
