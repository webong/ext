# frozen_string_literal: true

# The guest's event streams (EXT::IO::Guest::EventStreams): the shared cases every implementation
# runs (lib/pledge/testdata/v1/stream-cases.json), and the signals a guest sends over a connection.
require_relative "helper"
require "timeout"

class EventStreamsTest < Minitest::Test
  include TestHelper

  IDENT = { "id" => "example/streams", "revision" => "r1" }.freeze
  DESC = {
    "apiVersion" => "ext.io.pc/v1", "identity" => IDENT,
    "contracts" => [{ "name" => "ext.stream", "version" => "v2",
                      "operations" => P::EventStreams::OPERATIONS.map { |n| { "name" => n } } }],
    "reverse" => [{ "name" => "ext.stream.signal", "version" => "v2", "operations" => [{ "name" => "ready" }] }]
  }.freeze
  HELLO = { "apiVersion" => "ext.io.pc/v1", "id" => "hello", "operation" => "session.hello",
            "deadline" => "2999-01-01T00:00:00Z" }.freeze

  # Counts the signals instead of sending them.
  class Counted < P::EventStreams
    attr_reader :signals

    def signal(stream, _link)
      (@signals ||= Thread::Queue.new) << stream.id
    end
  end

  def eventually
    Timeout.timeout(5) { sleep 0.001 until yield }
  end

  def fill(value, ids)
    case value
    when Hash then value.transform_values { |v| fill(v, ids) }
    when String then ids.fetch(value, value)
    else value
    end
  end

  def test_shared_cases
    cases = fixture("stream-cases.json")["cases"]
    refute_empty cases
    cases.each { |c| run_case(c) }
  end

  def run_case(c)
    opened = Thread::Queue.new
    ends = []
    options = { capacity: 8 }.merge((c["options"] || {}).transform_keys(&:to_sym))
    streams = Counted.new(**options) do |_parameters|
      lambda do |stream|
        ending = Thread::Queue.new
        ends << ending
        opened << [stream, ending]
        error = ending.pop
        raise P::RemoteError.new(error["code"], error["message"]) if error.is_a?(Hash)
      end
    end
    ids = {}
    driven = {}
    c["steps"].each_with_index do |step, i|
      where = "#{c["name"]}, step #{i}: #{step}"
      stream, ending = driven[step["stream"]]
      if step.key?("call")
        begin
          answer = streams.answer(step["call"], fill(step["payload"], ids), step["scope"] || "host", nil)
        rescue P::RemoteError => e
          assert_equal step["error"], e.code, where
          next
        end
        refute step.key?("error"), where
        if step["call"] == "open"
          driven[step["as"]] = Timeout.timeout(5) { opened.pop }
          ids["$#{step["as"] || "id"}"] = answer.delete("id")
        end
        assert_equal step["response"], answer, where
      elsif step.key?("write")
        want = step["full"] ? P::StreamFull : (P::StreamClosed if step["closed"])
        if want
          assert_raises(want, where) { stream.write(step["write"], timeout: 0) }
        else
          stream.write(step["write"], timeout: 0)
        end
      elsif step.key?("finish")
        ending << (step["finish"] || :done)
        eventually { stream.instance_variable_get(:@state) != "running" }
      elsif step.key?("input")
        got = stream.input(timeout: 0)
        step["input"].nil? ? assert_nil(got, where) : assert_equal(step["input"], got, where)
      elsif step.key?("input_empty")
        assert_raises(P::StreamEmpty, P::StreamStopped, P::StreamClosed) { stream.input(timeout: 0) }
      elsif step.key?("stopping")
        assert_equal step["stopping"], stream.stopping?, where
      elsif step.key?("ready")
        count = -> { streams.signals ? streams.signals.length : 0 }
        eventually { count.call >= step["ready"] } # a finish signals just after its state shows
        assert_equal step["ready"], count.call, where
        streams.signals&.clear
      else
        flunk "an unknown #{where}"
      end
    end
    ends.each { |e| e << :done }
    assert streams.close, c["name"]
  end

  def open(streams, parameters = nil)
    streams.answer("open", { "parameters" => parameters }, "host", nil)["id"]
  end

  def read(streams, id, after = 0, ack = 0, limit = 256)
    streams.answer("read", { "id" => id, "after" => after, "ack" => ack, "limit" => limit, "wait_ms" => 1000 }, "host", nil)
  end

  def test_a_writer_waits_for_the_host
    streams = P::EventStreams.new(max_items: 10) { |count| ->(stream) { (1..count).each { |i| stream.write(i) } } }
    id = open(streams, 2000)
    seen = []
    state = "running"
    while state == "running"
      batch = read(streams, id, seen.length, seen.length, 7)
      seen.concat(batch["items"].map { |i| i["value"] })
      assert_operator batch["items"].length, :<=, 7
      state = batch["state"]
    end
    assert_equal [(1..2000).to_a, "done"], [seen, state]
    assert streams.close
  end

  def test_a_stop_wakes_the_work
    stopped = Thread::Queue.new
    streams = P::EventStreams.new do |_|
      lambda do |stream|
        stream.on_stop { stopped << true }
        stream.write("up")
        begin
          stream.input
        rescue P::StreamStopped
          stream.write("bye")
          raise
        end
      end
    end
    id = open(streams)
    assert_equal 1, read(streams, id)["items"].length
    streams.answer("stop", { "id" => id }, "host", nil)
    assert_equal [{ "seq" => 2, "value" => "bye" }], read(streams, id, 1)["items"]
    assert_equal({ "items" => [], "state" => "stopped" }, read(streams, id, 2))
    assert_equal 1, stopped.length
    assert streams.close
  end

  def test_a_close_ends_a_write_that_waits
    left = Thread::Queue.new
    streams = P::EventStreams.new(max_items: 1) do |_|
      lambda do |stream|
        stream.write(1)
        begin
          stream.write(2)
        rescue P::StreamClosed
          left << "closed"
        end
      end
    end
    id = open(streams)
    assert_equal 1, read(streams, id)["items"].length
    streams.answer("stop", { "id" => id }, "host", nil) # a stop alone does not
    sleep 0.05
    assert_empty left
    streams.answer("close", { "id" => id }, "host", nil)
    assert_equal "closed", Timeout.timeout(5) { left.pop }
    assert streams.close
  end

  def test_what_the_host_sees_of_a_failure
    failures = {
      "failed" => -> { raise KeyError, "password is hunter2" },
      "exit_1" => -> { raise P::RemoteError.new("exit_1", "it broke") }
    }
    failures.each do |code, fail|
      streams = P::EventStreams.new { |_| ->(_stream) { fail.call } }
      batch = read(streams, open(streams))
      assert_equal ["failed", code], [batch["state"], batch["error"]["code"]]
      refute_includes JSON.generate(batch), "hunter2"
      assert streams.close
    end
    streams = P::EventStreams.new { |_| ->(_stream) { Thread.current.kill } }
    assert_equal "failed", read(streams, open(streams))["state"]
    assert streams.close
  end

  def test_values
    works = Thread::Queue.new
    streams = P::EventStreams.new do |_|
      lambda do |stream|
        works << stream
        stream.input
      end
    end
    id = open(streams)
    stream = Timeout.timeout(5) { works.pop }
    deep = 60.times.reduce(0) { |value, _| [value] } # as deep as an answer can carry
    [Float::NAN, "\xff", Object.new, "x" * (1 << 20), [deep]].each { |bad| assert_raises(ArgumentError) { stream.write(bad) } }
    value = { text: "h\u00e9llo" }
    stream.write(value)
    value[:text] = "changed"
    stream.write(deep)
    assert_equal [{ "seq" => 1, "value" => { "text" => "h\u00e9llo" } }, { "seq" => 2, "value" => deep }], read(streams, id)["items"]
    assert streams.close
  end

  def request(id, operation, payload)
    { "apiVersion" => "ext.io.pc/v1", "id" => id, "plugin" => IDENT, "contract" => { "name" => "ext.stream", "version" => "v2" },
      "operation" => operation, "deadline" => "2999-01-01T00:00:00Z", "payload" => payload }
  end

  # Signals share the connection with calls: their answers never reach a handler.
  def test_a_signal_over_a_connection
    streams = P::EventStreams.new { |_| ->(stream) { stream.write(stream.input) } }
    guest = P::Guest.new(DESC, P::Capability::Router.new.event_streams(streams))
    input, to = IO.pipe(binmode: true)
    from, output = IO.pipe(binmode: true)
    server = Thread.new { P.serve(guest, input, output) }
    say = lambda do |frame|
      to.write(frames(frame))
      to.flush
    end
    hear = -> { JSON.parse(Timeout.timeout(5) { from.gets }) }
    say.call(HELLO)
    hear.call
    say.call(request("1", "open", { "parameters" => nil }))
    id = hear.call["payload"]["id"]
    say.call(request("2", "read", { "id" => id, "limit" => 5 }))
    assert_equal({ "items" => [], "state" => "running" }, hear.call["payload"])
    say.call(request("3", "send", { "id" => id, "input" => 1, "value" => "x" }))
    signal = [hear.call, hear.call].find { |f| f.key?("frame") } # the answer comes in either order
    P::Frames.validate_reverse_request(signal)
    assert_equal ["ext.stream.signal", "ready", { "id" => id }], [signal["contract"]["name"], signal["operation"], signal["payload"]]
    answer = { "frame" => "reverse_response", "apiVersion" => "ext.io.pc/v1", "id" => signal["id"], "payload" => {} }
    say.call(answer)
    say.call(request("4", "read", { "id" => id, "limit" => 5 }))
    assert_equal [{ "seq" => 1, "value" => "x" }], hear.call["payload"]["items"]
    to.close
    assert server.join(5)
    assert streams.close
    # An answer to nothing the guest sent still ends the session.
    assert_raises(P::ProtocolError) { P.serve(guest, StringIO.new(frames(HELLO, answer)), StringIO.new) }
  ensure
    [input, to, from, output].compact.each(&:close)
  end
end
