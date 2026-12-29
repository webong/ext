# frozen_string_literal: true

# A file of the tree, loaded by init.rb's require_relative from the tree's own bytes.
module ExtSourceConformance
  class Handler
    def call(_contract, operation, payload)
      case operation
      when "wait"
        # A source guest runs on the host's thread: it watches its own deadline.
        sleep([EXT::IO::Guest.current_call.remaining, 0].max + 0.05)
      when "private-error" then raise "secret diagnostic"
      when "public-error" then raise EXT::IO::Guest::RemoteError.new("busy", "try later", retry_after_ms: 10)
      end
      payload
    end
  end
end
