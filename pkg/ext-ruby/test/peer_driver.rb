# frozen_string_literal: true

# JSON-line bridge for the shared native peer cases. The controller owns policy.
$LOAD_PATH.unshift(File.expand_path("../lib", __dir__))
require "ext_io/host"

engine = EXT::IO::Host::Engine.new(ENV.fetch("EXT_PLEDGE_LIBRARY"))
handles = {}
STDOUT.sync = true

begin
  STDIN.each_line do |line|
    command = JSON.parse(line)
    method = command.fetch("method")
    name = command.fetch("name")
    input = command.fetch("input", {}).transform_keys(&:to_sym)
    begin
      result = if method == "open"
                 raise EXT::IO::Host::HostError.new(18, "exists", "peer open") if handles.key?(name)

                 handles[name] = engine.peer(**input)
                 nil
               else
                 peer = handles[name] || raise(EXT::IO::Host::HostError.new(10, "not_found", "peer lookup"))
                 case method
                 when "start", "events", "answer"
                   peer.public_send(method, **input)
                 when "status", "stop"
                   peer.public_send(method)
                 when "close"
                   handles.delete(name).close
                 else
                   raise EXT::IO::Host::HostError.new(1, "invalid", "peer driver method")
                 end
               end
      puts JSON.generate(status: "ok", result: result)
    rescue EXT::IO::Host::HostError => e
      puts JSON.generate(status: e.status, diagnostic: e.message)
    end
  end
ensure
  handles.each_value(&:close)
end
