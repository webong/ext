# frozen_string_literal: true

module EXT
  module IO
    module Host
      # The host's side of one event stream (+ext.stream/v2+, docs/adr-event-streams.md), on the
      # engine's stream object: the engine keeps the position, checks that no item is missing and waits
      # for the guest's signals. Session#open_stream and Session#resume_stream make one.
      #
      # Its methods may be called from several threads: a #send_input or #stop goes through while a
      # #read waits. They raise HostError, with +status+ +not_found+ when the stream did not survive
      # and +closed+ once the session has ended.
      class Stream
        include Enumerable

        Item = Struct.new(:seq, :value)
        # What a read returns. +state+ is +running+, +done+, +stopped+ or +failed+ (with +error+, a
        # RemoteError); the last three come with or after the last item.
        Batch = Struct.new(:items, :state, :error)
        # What to keep to read a stream on later (Session#resume_stream). A host that stores items
        # keeps the number of the last one it stored as +after+, not the last one read.
        Position = Struct.new(:id, :lifetime, :after, :input)

        # @private
        def initialize(native)
          @native = native
          begin
            refused = remote_error(call("start")["error"])
            raise refused if refused
          rescue Exception # rubocop:disable Lint/RescueException - an interrupt too
            detach
            raise
          end
        end

        # The items after the last ones read, at most +limit+, once there are any or the stream has
        # ended; a Batch with no items and state +running+ after +timeout+ seconds (nil: as long as it
        # takes). After a failure the same read gets the same items.
        def read(timeout: nil, limit: 256)
          deadline = timeout && now + timeout
          loop do
            # A second at a time, so that an interrupt is raised soon.
            left = deadline ? (deadline - now).clamp(0.0, 1.0) : 1.0
            answer = call("read", "timeout_ms" => (left * 1000).to_i, "limit" => limit)
            items = answer["items"].map { |i| Item.new(i["seq"], i["value"]) }
            batch = Batch.new(items, answer["state"], remote_error(answer["error"]))
            return batch if !items.empty? || batch.state != "running" || (deadline && now >= deadline)
          end
        end

        # Every item up to +seq+ is stored, so the guest may forget them; it is told with the next
        # read. The guest stops producing once it keeps as many items as it allows, so a host that
        # never acknowledges stalls the work.
        def ack(seq)
          call("ack", "seq" => seq)
          nil
        end

        # Yields each Item, to the end of the stream, and acknowledges it once the block returns, so
        # store it in the block. A failed stream raises its RemoteError after its last item.
        def each
          return enum_for(:each) unless block_given?

          loop do
            batch = read
            batch.items.each do |item|
              yield item
              ack(item.seq)
            end
            raise batch.error if batch.state == "failed"
            return self if batch.state != "running"
          end
        end

        # Gives the work one input, any JSON value. HostError +capacity+: the guest's queue is full;
        # +sequence+: the work has ended. After any other failure, sending the same value again has no
        # second effect.
        def send_input(value)
          call("send", "value" => value)
          nil
        end

        # Asks the work to end; what it still produces is read as before.
        def stop
          call("stop")
          nil
        end

        def position
          at = call("position")
          Position.new(at["id"], at["lifetime"], at["after"], at["input"])
        end

        # Has the guest forget the stream, stopping its work, and releases it here.
        def close
          call("close")
          nil
        ensure
          detach
        end

        # Releases the stream here and leaves it in the guest. A read that waits ends with +closed+.
        def detach
          @native.close
        end

        private

        def call(operation, input = {})
          JSON.parse(@native.call(operation, JSON.generate(input)))
        end

        def remote_error(error)
          return nil if error.nil?

          RemoteError.new(error["code"], error["message"], retry_after_ms: error["retryAfterMilliseconds"])
        end

        def now
          Process.clock_gettime(Process::CLOCK_MONOTONIC)
        end
      end
    end
  end
end
