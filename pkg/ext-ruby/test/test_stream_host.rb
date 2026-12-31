# frozen_string_literal: true

# Event streams through EXT::IO::Host, from a Ruby guest as a process and as a source tree in this
# process. The hosts offer no services: the engine takes the guest's signals itself, and the poll is
# far longer than a test, so a read that waited for it would fail. It has the needs of
# test_frames_host.rb; scripts/host-cases.sh runs it.
require_relative "helper"
require "rbconfig"
require "timeout"

module StreamSuite
  TREE = File.expand_path("testdata/stream_source_guest", __dir__)
  DESCRIPTOR = {
    "apiVersion" => "ext.io.pc/v1", "identity" => { "id" => "example/streams", "revision" => "r1" },
    "contracts" => [{ "name" => "ext.stream", "version" => "v2",
                      "operations" => %w[open read send stop close].map { |n| { "name" => n } } }],
    "reverse" => [{ "name" => "ext.stream.signal", "version" => "v2", "operations" => [{ "name" => "ready" }] }]
  }.freeze

  def self.engine
    @engine ||= EXT::IO::Host::Engine.new
  end

  def setup
    why = begin
      require "ext_io/host"
      ENV.fetch("EXT_HOST_LIBRARY", "").empty? ? "set EXT_HOST_LIBRARY, or run scripts/host-cases.sh" : nil
    rescue LoadError => e
      "the native extension did not load (scripts/ext-ruby-host.sh builds it): #{e.message}"
    end
    raise why if why && ENV["EXT_HOST_REQUIRED"] == "1"
    skip why if why
    @engine = StreamSuite.engine
    @h = make
    @h.start(10.0)
  end

  def teardown
    @h&.destroy
  end

  def open(count)
    @h.open_stream({ "count" => count }, poll: 3600)
  end

  def refused(status, &block)
    assert_equal status, assert_raises(EXT::IO::Host::HostError, &block).status
  end

  def items(batch)
    batch.items.map(&:to_a)
  end

  def test_a_stream
    stream = open(500)
    seen = []
    while seen.length < 500
      batch = stream.read(timeout: 10)
      refute_empty batch.items
      seen.concat(items(batch))
      stream.ack(batch.items.last.seq)
    end
    assert_equal (1..500).map { |i| [i, i] }, seen
    assert_equal [[], "running", nil], stream.read(timeout: 0.05).to_a
    # Input goes through while a read waits, and its echo ends that read.
    sender = Thread.new do
      sleep 0.1
      stream.send_input("hello")
    end
    began = Process.clock_gettime(Process::CLOCK_MONOTONIC)
    assert_equal [[501, "hello"]], items(stream.read(timeout: 10))
    assert_operator Process.clock_gettime(Process::CLOCK_MONOTONIC) - began, :<, 5
    sender.join
    # Leave it, and read on from the item before.
    at = stream.position
    assert_equal ["process", 501, 1], [at.lifetime, at.after, at.input]
    stream.detach
    refused("closed") { stream.read }
    @h.resume_stream(at.id, after: 500, input: at.input, poll: 3600) do |again|
      assert_equal [[501, "hello"]], items(again.read(timeout: 10))
      again.send_input("more")
      assert_equal [[502, "more"]], items(again.read(timeout: 10))
      again.stop
      assert_equal ["bye"], again.map(&:value)
      assert_equal "stopped", again.read(timeout: 10).state
      refused("sequence") { again.send_input("late") }
      again.close
    end
    @h.resume_stream(at.id, after: 500, input: at.input) { |gone| refused("not_found") { gone.read(timeout: 10) } }
    assert_equal "ready", @h.state
  end

  def test_refusals
    assert_equal "invalid", assert_raises(EXT::IO::Guest::RemoteError) { @h.open_stream({ "count" => "many" }) }.code
    # A tree is evaluated once per process, so a stream another test left may still count.
    streams = []
    full = assert_raises(EXT::IO::Guest::RemoteError) { streams << open(0) while streams.length < 5 }
    assert_equal "busy", full.code
    refute_empty streams
    streams.each(&:close)
    open(0).close
  end

  def test_a_read_ends_with_the_session
    stream = open(0)
    reader = Thread.new { stream.read }
    reader.report_on_exception = false
    sleep 0.1
    @h.close
    assert_equal "closed", assert_raises(EXT::IO::Host::HostError) { reader.value }.status
    @h.destroy
    refused("closed") { stream.read }
    stream.detach
  end

  def test_an_interrupt_ends_a_read
    stream = open(0)
    assert_raises(Timeout::Error) { Timeout.timeout(0.1) { stream.read } }
    stream.send_input(1)
    assert_equal [[1, 1]], items(stream.read(timeout: 10))
    stream.close
  end

  def test_collection
    10.times do
      id = open(0).position.id
      GC.start
      @h.resume_stream(id, &:close)
    end
    20.times { make.start(10.0) } # hosts and their streams, freed in any order
    3.times { GC.start }
  end
end

class ProcessStreamTest < Minitest::Test
  include StreamSuite

  def make
    @engine.process(StreamSuite::DESCRIPTOR, RbConfig.ruby, arguments: [File.expand_path("stream_guest.rb", __dir__)],
                    verify: ->(_) { true }, authorize: ->(_) { true })
  end
end

class SourceStreamTest < Minitest::Test
  include StreamSuite

  def make
    @engine.source(StreamSuite::DESCRIPTOR, StreamSuite::TREE, @engine.directory_digest(StreamSuite::TREE),
                   verify: ->(_) { true }, authorize: ->(_) { true })
  end
end
