# frozen_string_literal: true

# The reference conformance guest as a ruby-source guest: the tree EXT::IO::Host::Engine#source
# evaluates in the host's process (test/test_source.rb). It answers the shared host cases
# (lib/pledge/testdata/v1/host-cases.json) as the Go reference guest does.
require_relative "lib/handler"

EXT::IO::Guest::Guest.new(
  {
    "apiVersion" => "ext.io.pc/v1",
    "identity" => { "id" => "ext/conformance", "revision" => "fixture-1" },
    "contracts" => [{
      "name" => "ext.conformance",
      "version" => "v1",
      "operations" => [{ "name" => "echo" }, { "name" => "wait" }, { "name" => "private-error" }, { "name" => "public-error" }]
    }]
  },
  ExtSourceConformance::Handler.new,
  redact_errors: true
)
