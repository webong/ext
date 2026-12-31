# frozen_string_literal: true

# A guest with event streams, as a ruby-source tree and, run by test/stream_guest.rb, as a process: a
# stream writes the numbers from 1 to +count+, then echoes its input until it is stopped, and then
# writes "bye".
streams = EXT::IO::Guest::EventStreams.new(capacity: 4, max_items: 50, lifetime: "process") do |parameters|
  count = parameters["count"] if parameters.is_a?(Hash)
  raise EXT::IO::Guest::RemoteError.new("invalid", "count is a number") unless count.is_a?(Integer)

  lambda do |stream|
    (1..count).each { |i| stream.write(i) }
    begin
      loop { stream.write(stream.input) }
    rescue EXT::IO::Guest::StreamStopped
      stream.write("bye")
    end
  end
end

EXT::IO::Guest::Guest.new(
  {
    "apiVersion" => "ext.io.pc/v1",
    "identity" => { "id" => "example/streams", "revision" => "r1" },
    "contracts" => [{ "name" => "ext.stream", "version" => "v2",
                      "operations" => %w[open read send stop close].map { |name| { "name" => name } } }],
    "reverse" => [{ "name" => "ext.stream.signal", "version" => "v2", "operations" => [{ "name" => "ready" }] }]
  },
  EXT::IO::Guest::Capability::Router.new.event_streams(streams)
)
