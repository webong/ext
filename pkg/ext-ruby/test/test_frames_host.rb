# frozen_string_literal: true

# Progress events and reverse calls through EXT::IO::Host, on the frames conformance guest
# (lib/pledge/testdata/v1/frames-descriptor.json) twice: as a process (test/frames_guest.rb) and as
# a ruby-source guest (test/testdata/frames_source_guest). The cases are those of the Go frames
# suite (pkg/ext-go/engine/plugin/plugintest/frames.go) that a guest which reads inline answers.
#
# It needs the native extension on the load path (scripts/ext-ruby-host.sh builds it) and the
# engine's shared library (EXT_HOST_LIBRARY). Without them these tests are skipped, or fail when
# EXT_HOST_REQUIRED=1. scripts/host-cases.sh runs it.
require_relative "helper"
require "rbconfig"

module FramesSuite
  include TestHelper

  REQUIRED = ENV["EXT_HOST_REQUIRED"] == "1"
  CONTRACT = { "name" => "ext.frames", "version" => "v1" }.freeze

  # The host side of host.svc v1, as the Go suite serves it.
  class Services
    attr_reader :authorized, :handled, :threads

    def initialize
      @authorized = []
      @handled = []
      @threads = []
    end

    def authorize(call)
      @authorized << call.request
      call.request["operation"] != "secret"
    end

    def handle(call)
      @handled << call.request
      @threads << Thread.current
      case call.request["operation"]
      when "sign" then "signed"
      when "empty" then nil
      when "errok" then raise EXT::IO::Host::RemoteError.new("policy", "refused for you", retry_after_ms: 5)
      when "errretryok" then raise EXT::IO::Host::RemoteError.new("policy", "x", retry_after_ms: 31_536_000_000)
      when "big" then "0123456789" * 7
      else raise "boom"
      end
    end
  end

  def setup
    why = begin
      require "ext_io/host"
      ENV.fetch("EXT_HOST_LIBRARY", "").empty? ? "set EXT_HOST_LIBRARY, or run scripts/host-cases.sh" : nil
    rescue LoadError => e
      "the native extension did not load (scripts/ext-ruby-host.sh builds it): #{e.message}"
    end
    raise why if why && REQUIRED
    skip why if why
    @engine = FramesSuite.engine
    @descriptor = fixture("frames-descriptor.json")
    @hosts = []
  end

  def teardown
    (@hosts || []).each(&:destroy)
  end

  def self.engine
    @engine ||= EXT::IO::Host::Engine.new
  end

  def open(services: true)
    h = make
    @hosts << h
    s = Services.new
    h.serve(authorize: s.method(:authorize), handle: s.method(:handle), timeout: 5.0, max_payload_bytes: 64) if services
    h.start(5.0)
    [h, s]
  end

  def run_op(h, op, payload = nil, events: nil, **rate)
    return h.call(CONTRACT, op, payload, timeout: 5.0) if events.nil?

    h.call(CONTRACT, op, payload, timeout: 5.0, **rate) { |e| events << e }
  end

  def test_progress_events_in_order
    h, = open
    events = []
    assert_equal({ "done" => true }, run_op(h, "stream", events: events))
    assert_equal([
                   { "kind" => "progress", "completed" => 1, "total" => 3 },
                   { "kind" => "log", "stream" => "out", "text" => "hello" },
                   { "kind" => "log", "stream" => "err", "text" => "oops" }
                 ], events)
    # A call that asks for no events gets the same result.
    assert_equal({ "done" => true }, run_op(h, "stream"))
    assert_equal "ready", h.state
  end

  def test_progress_flood_is_limited_and_counted
    h, = open
    events = []
    out = run_op(h, "flood", { "count" => 300 }, events: events, events_per_second: 5)
    delivered = events.count { |e| e["text"] }
    reported = events.sum { |e| e.fetch("dropped", 0) }
    assert_includes 10..60, delivered
    assert_equal 300, delivered + out["dropped"]
    assert_equal out["dropped"], reported
  end

  def test_progress_limits_reach_the_guest
    h, = open
    [
      [{}, { "declared" => true, "events" => 50, "bytes" => 65_536 }],
      [{ events_per_second: 7, bytes_per_second: 900 }, { "declared" => true, "events" => 7, "bytes" => 900 }],
      [{ events_per_second: 7 }, { "declared" => true, "events" => 7, "bytes" => 65_536 }]
    ].each do |rate, want|
      assert_equal want, run_op(h, "limits", events: [], **rate), rate.inspect
    end
  end

  def test_progress_undeclared_operation
    h, = open
    events = []
    assert_equal({ "unsupported" => true, "limits" => false }, run_op(h, "plain", events: events))
    assert_empty events
  end

  def test_progress_text_is_split_on_characters
    h, = open
    long = "#{"a" * 2047}\u20ac#{"b" * 10}#{"\u00e9" * 2000}"
    events = []
    out = run_op(h, "split", { "text" => long }, events: events)
    assert_operator events.length, :>=, 3
    assert_equal long, events.map { |e| e["text"] }.join
    assert(events.all? { |e| e["text"].bytesize <= 2048 && e["stream"] == "out" })
    assert_equal events.length, out["pieces"]
  end

  def test_a_progress_block_that_raises_is_raised_after_the_call
    h, = open
    assert_raises(ArgumentError) { h.call(CONTRACT, "stream", timeout: 5.0) { raise ArgumentError, "no thanks" } }
    assert_equal "ready", h.state
    assert_equal({ "done" => true }, run_op(h, "stream"))
  end

  def test_reverse_answers
    h, = open
    [
      ["sign", { "n" => 1 }, { "result" => "signed" }],
      ["empty", nil, { "result" => nil }],
      ["secret", nil, { "error" => { "code" => "denied", "message" => "reverse call refused" } }],
      ["fail", nil, { "error" => { "code" => "operation_failed", "message" => "host service failed" } }],
      ["errok", nil, { "error" => { "code" => "policy", "message" => "refused for you", "retry" => 5 } }],
      ["errretryok", nil, { "error" => { "code" => "policy", "message" => "x", "retry" => 31_536_000_000 } }],
      ["big", nil, { "error" => { "code" => "too_large", "message" => "reverse call refused" } }]
    ].each do |op, payload, want|
      assert_equal want, run_op(h, "call", { "op" => op, "payload" => payload }), op
    end
    assert_equal "ready", h.state
  end

  def test_reverse_request_as_the_host_saw_it
    h, s = open
    run_op(h, "call", { "op" => "sign", "payload" => { "n" => 1 } })
    r = s.handled.last
    assert_equal [{ "name" => "host.svc", "version" => "v1" }, "sign", "signing", { "n" => 1 }],
                 [r["contract"], r["operation"], r["surface"], r["payload"]]
    refute_empty r["parent"].to_s
    refute_empty r["deadline"].to_s
  end

  def test_reverse_undeclared_is_refused_by_the_guest
    h, s = open
    assert_equal "reverse_undeclared", run_op(h, "call", { "op" => "nothere" })["error"]["code"]
    assert_empty s.authorized
  end

  def test_reverse_calls_in_sequence
    h, = open
    assert_equal({ "first" => "signed", "second" => "signed" }, run_op(h, "twice"))
  end

  def test_reverse_without_services_is_unavailable
    h, = open(services: false)
    assert_equal "reverse_unavailable", run_op(h, "call", { "op" => "sign" })["error"]["code"]
  end

  def test_progress_and_reverse_in_one_session
    h, = open
    events = []
    assert_equal({ "done" => true }, run_op(h, "stream", events: events))
    assert_equal({ "result" => "signed" }, run_op(h, "call", { "op" => "sign" }))
    assert_equal 3, events.length
  end

  def test_hooks_and_progress_run_on_the_calling_thread
    h, s = open
    threads = []
    h.call(CONTRACT, "stream", timeout: 5.0) { threads << Thread.current }
    run_op(h, "call", { "op" => "sign" })
    assert_equal [Thread.current], (threads + s.threads).uniq
  end
end

# test/frames_guest.rb as a JSON-line process.
class ProcessFramesTest < Minitest::Test
  include FramesSuite

  def make
    @engine.process(@descriptor, RbConfig.ruby, arguments: [File.expand_path("frames_guest.rb", __dir__)])
  end
end

# test/testdata/frames_source_guest as a ruby-source guest.
class SourceFramesTest < Minitest::Test
  include FramesSuite

  TREE = File.expand_path("testdata/frames_source_guest", __dir__)

  def make
    @engine.source(@descriptor, TREE, @engine.directory_digest(TREE))
  end
end
