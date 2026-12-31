# frozen_string_literal: true

require "securerandom"
require_relative "frames"
require_relative "guest"

module EXT
  module IO
    module Guest
      # The host closed the stream, or its work has ended: return from the work.
      class StreamClosed < StandardError; end
      # The host asked the work to stop, and no input is left. What the work still writes is read.
      class StreamStopped < StandardError; end
      # The stream keeps as many items as it may, and the host acknowledged none in time.
      class StreamFull < StandardError; end
      # No input came in time.
      class StreamEmpty < StandardError; end

      # Event streams (+ext.stream/v2+, docs/adr-event-streams.md): streams of numbered items that are
      # kept until the host acknowledges them, so neither a slow host nor a lost answer loses one, and
      # that take input and a stop from the host.
      #
      #   streams = EXT::IO::Guest::EventStreams.new do |parameters|
      #     ->(stream) { tail(parameters["path"]) { |line| stream.write(line) } } # on its own thread
      #   end
      #   EXT::IO::Guest.serve_stdio("plugin.json", EXT::IO::Guest::Capability::Router.new.event_streams(streams))
      #   streams.close
      #
      # The descriptor lists the contract's five operations (open, read, send, stop, close) and, under
      # +reverse+, +ready+ of +ext.stream.signal/v2+: the guest then tells the host at once when a
      # stream has something, and the host need not wait inside it.
      #
      # The block checks what the host asked for and returns the work, which gets the Stream; what it
      # raises as RemoteError reaches the host. A stream ends when its work returns: +done+, or
      # +stopped+ if the host asked. When the work raises RemoteError it is +failed+ with that code and
      # message; any other exception is reported only as +failed+, since its text may be private.
      class EventStreams
        CONTRACT = ["ext.stream", "v2"].freeze
        SIGNAL = ["ext.stream.signal", "v2"].freeze
        OPERATIONS = %w[open read send stop close].freeze
        FIELDS = {
          "open" => %w[parameters], "read" => %w[id after ack limit wait_ms], "send" => %w[id input value],
          "stop" => %w[id], "close" => %w[id]
        }.freeze
        LIFETIMES = %w[session process durable].freeze
        MAX_ITEMS = 256
        MAX_BATCH_BYTES = 1 << 20
        MAX_WAIT_MS = 1000
        FAILED = { "code" => "failed", "message" => "the stream's work failed" }.freeze
        private_constant :FIELDS, :FAILED

        # Values with their total size.
        class Queue # :nodoc:
          attr_reader :entries

          def initialize
            @entries = []
            @size = 0
          end

          def length
            @entries.length
          end

          def add(entry)
            @entries << entry
            @size += entry[1]
          end

          def take
            value, size = @entries.shift
            @size -= size
            value
          end

          # The first always does, as one is bounded alone.
          def fits?(size, count, most)
            @entries.empty? || (@entries.length < count && @size + size <= most)
          end
        end
        private_constant :Queue

        # The work's side of one stream. Its methods may be called from any thread until the work
        # returns.
        class Stream
          attr_reader :id

          def initialize(owner, lock, bounds, scope, link) # :nodoc:
            @owner = owner
            @lock = lock
            @bounds = bounds
            @id = SecureRandom.hex(24)
            @scope = scope
            @link = link
            @changed = ConditionVariable.new
            @items = Queue.new # what the host has not acknowledged
            @last = 0          # the number of the newest item
            @inputs = Queue.new
            @input = 0         # the number of the newest input taken from the host
            @state = "running"
            @error = nil
            @stopping = false
            @closed = false
            @hungry = false    # the host read to the end: the next change is worth a signal
            @stops = []
          end

          # True once the host stopped or closed the stream.
          def stopping?
            @stopping
          end

          # Calls the block once when the host stops or closes the stream (at once if it has), for
          # work that waits in something else, such as a child process. It runs on the thread that
          # serves the host, so it must return promptly.
          def on_stop(&block)
            raise ArgumentError, "a block is required" unless block

            @lock.synchronize do
              unless @stopping
                @stops << block
                return nil
              end
            end
            block.call
            nil
          end

          # Adds one item: any JSON value of at most 1 MiB.
          #
          # While the stream keeps as many items as it may, this waits for the host to acknowledge
          # some, so the work slows to the host's pace; after +timeout+ seconds (nil: as long as it
          # takes) it raises StreamFull with nothing added. A stopped stream may still be written to.
          # StreamClosed says that nobody will read it: the work should return.
          def write(value, timeout: nil)
            entry = EventStreams.encoded(value)
            deadline = timeout && EventStreams.now + timeout
            signal = @lock.synchronize do
              loop do
                raise StreamClosed, "the stream is closed" if @closed || @state != "running"
                break if @items.fits?(entry[1], @bounds[:max_items], @bounds[:max_bytes])
                raise StreamFull, "the host has not acknowledged the stream's items" unless wait(deadline)
              end
              @items.add(entry)
              @last += 1
              news
            end
            send_signal if signal
            nil
          end

          # Takes the next value the host sent, waiting +timeout+ seconds for one (nil: as long as it
          # takes). Raises StreamEmpty when none came, StreamStopped when none is left and the host
          # asked the work to stop, and StreamClosed after a close.
          def input(timeout: nil)
            deadline = timeout && EventStreams.now + timeout
            @lock.synchronize do
              loop do
                raise StreamClosed, "the stream is closed" if @closed
                return @inputs.take if @inputs.length.positive?
                raise StreamStopped, "the host stopped the stream" if @stopping
                raise StreamEmpty, "no input" unless wait(deadline)
              end
            end
          end

          # The rest is the owner's; all but finish are called under its lock.

          attr_reader :scope # :nodoc:
          attr_writer :link # :nodoc:

          def finish(state, error) # :nodoc:
            signal = @lock.synchronize do
              @state = state
              @error = error
              @stops = []
              news
            end
            send_signal if signal
          end

          def read(after, ack, limit, wait_ms) # :nodoc:
            deadline = EventStreams.now + (wait_ms / 1000.0)
            raise EventStreams.invalid if after > @last

            stale(after)
            if ack > forgotten
              @items.take while ack > forgotten
              @changed.broadcast # the work may be waiting for the room
            end
            while @last <= after && @state == "running" && wait(deadline)
              raise RemoteError.new("not_found", "no such stream") if @closed
            end
            stale(after)
            items = []
            size = 0
            @items.entries.drop(after - forgotten).each do |value, bytes|
              break if items.length == limit || (!items.empty? && size + bytes > MAX_BATCH_BYTES)

              size += bytes
              items << { "seq" => after + items.length + 1, "value" => value }
            end
            batch = { "items" => items, "state" => "running" }
            if after + items.length == @last
              batch["state"] = @state
              batch["error"] = @error if @error
              @hungry = @state == "running"
            end
            batch
          end

          def take_input(number, entry) # :nodoc:
            return if number <= @input # taken already: its answer was lost
            raise EventStreams.invalid if number != @input + 1
            raise RemoteError.new("stale", "the work has ended") if @state != "running"
            unless @inputs.fits?(entry[1], @bounds[:max_inputs], @bounds[:max_bytes])
              raise RemoteError.new("busy", "the stream's input is full")
            end

            @inputs.add(entry)
            @input = number
            @changed.broadcast
          end

          # Returns the blocks to call once the lock is released.
          def stop(close) # :nodoc:
            stops = @stops
            @stops = []
            @stopping = true
            @closed ||= close
            @changed.broadcast
            stops
          end

          private

          def wait(deadline)
            left = deadline && deadline - EventStreams.now
            return false if left && left <= 0

            @changed.wait(@lock, left)
            true
          end

          def forgotten
            @last - @items.length
          end

          def stale(after)
            raise RemoteError.new("stale", "the position was acknowledged and forgotten") if after < forgotten
          end

          def news
            @changed.broadcast
            signal = @hungry && !@closed
            @hungry = false
            signal
          end

          # A hint: when it is lost, the host asks on its timer.
          def send_signal
            @owner.signal(self, @link)
          end
        end

        class << self
          def invalid # :nodoc:
            RemoteError.new("invalid", "invalid stream request")
          end

          def now # :nodoc:
            Process.clock_gettime(Process::CLOCK_MONOTONIC)
          end

          # The value as the host will read it, with its size as compact JSON.
          def encoded(value) # :nodoc:
            out = +""
            Encoder.write(value, out, 0, false)
            raise ArgumentError, "a stream value is at most 1 MiB of JSON" if out.bytesize > MAX_BATCH_BYTES

            # Read inside the four levels of a read's answer, which count to the wire's 64.
            [EXT::IO::Guest.decode_frame("[[[[#{out}]]]]")[0][0][0][0], out.bytesize]
          rescue EncodeError, ProtocolError, SystemStackError => e
            raise ArgumentError, "not a value the wire can carry: #{e.message}"
          end
        end

        # +capacity+ is the streams open at once (a finished one counts until the host closes it),
        # +max_items+ and +max_inputs+ what one keeps, +max_bytes+ the bytes of each, and +lifetime+
        # what the streams outlive: +session+, +process+ (the guest can be reached again) or +durable+.
        # +scope+ is called with the CallInfo and gives the subject the call acts for, from what the
        # host vouches for; only the scope that opened a stream reaches it. Without one, every call is
        # the one host's.
        def initialize(capacity: 16, max_items: 1024, max_inputs: 64, max_bytes: 4 << 20, lifetime: "session",
                       scope: nil, &open)
          raise ArgumentError, "a block is required" unless open
          unless capacity.between?(1, 1024) && max_items >= 1 && max_inputs >= 1 && max_bytes >= MAX_BATCH_BYTES
            raise ArgumentError, "the bounds are out of range"
          end
          raise ArgumentError, "lifetime is session, process or durable" unless LIFETIMES.include?(lifetime)

          @open = open
          @capacity = capacity
          @bounds = { max_items: max_items, max_inputs: max_inputs, max_bytes: max_bytes }.freeze
          @lifetime = lifetime
          @scope = scope
          @lock = Mutex.new
          @streams = {}
          @threads = {}
          @opening = 0
          @closed = false
        end

        # Answers one operation of the contract for the call being handled.
        def call(operation, payload)
          info = EXT::IO::Guest.current_call
          scope = @scope ? @scope.call(info) : "host"
          raise RemoteError.new("denied", "stream access denied") unless scope.is_a?(String) && !scope.empty?

          answer(operation, payload, scope, info&.link)
        end

        def answer(operation, payload, scope, link) # :nodoc:
          fields = FIELDS[operation]
          raise RemoteError.new("unsupported", "operation is not implemented") if fields.nil?
          raise EventStreams.invalid unless payload.is_a?(Hash) && (payload.keys - fields).empty?

          case operation
          when "open" then start(payload, scope, link)
          when "read" then read(payload, scope, link)
          when "send" then take_input(payload, scope, link)
          else stop(payload, scope, link, operation == "close")
          end
        end

        # Closes every stream, refuses new ones, and waits up to +timeout+ seconds for the work to end.
        # Returns whether it did.
        def close(timeout: 5.0)
          stops = []
          threads = @lock.synchronize do
            @closed = true
            @streams.each_value { |stream| stops.concat(stream.stop(true)) }
            @streams.clear
            @threads.keys
          end
          call_all(stops)
          deadline = EventStreams.now + timeout
          threads.reject { |t| t == Thread.current }.map { |t| t.join([deadline - EventStreams.now, 0].max) }.all?
        end

        def signal(stream, link) # :nodoc:
          link&.signal(*SIGNAL, "ready", { "id" => stream.id })
        end

        private

        def start(payload, scope, link)
          raise EventStreams.invalid unless payload.key?("parameters")

          @lock.synchronize do
            raise RemoteError.new("closed", "the guest is closing") if @closed
            raise RemoteError.new("busy", "too many streams are open") if @streams.length + @opening >= @capacity

            @opening += 1
          end
          stream = nil
          begin
            work = @open.call(payload["parameters"])
            raise TypeError, "the block must return the stream's work" unless work.respond_to?(:call)

            stream = Stream.new(self, @lock, @bounds, scope, link)
          ensure
            started = @lock.synchronize do
              @opening -= 1
              if stream && !@closed
                @streams[stream.id] = stream
                # The thread's first act takes this lock, so it is listed before it can leave.
                thread = Thread.new { run(stream, work) }
                thread.name = "ext-stream"
                @threads[thread] = true
              end
            end
          end
          raise RemoteError.new("closed", "the guest is closing") unless started

          { "id" => stream.id, "lifetime" => @lifetime }
        end

        def run(stream, work)
          @lock.synchronize { nil }
          state = "failed" # when the thread is killed
          error = FAILED
          begin
            work.call(stream)
            state = stream.stopping? ? "stopped" : "done"
            error = nil
          rescue StreamStopped, StreamClosed
            state = "stopped"
            error = nil
          rescue RemoteError => e
            error = e.to_wire
          rescue Exception # rubocop:disable Lint/RescueException - the work's boundary
            nil
          ensure
            stream.finish(state, error)
          end
        ensure
          @lock.synchronize { @threads.delete(Thread.current) }
        end

        # The numbers of a request, checked; absent is zero.
        def numbers(payload, *names)
          names.map do |name|
            value = payload.fetch(name, 0)
            raise EventStreams.invalid unless value.is_a?(Integer) && value >= 0

            value
          end
        end

        # Under the lock.
        def find(payload, scope, link)
          id = payload["id"]
          raise EventStreams.invalid unless id.is_a?(String) && id.length.between?(1, 64)

          stream = @streams[id]
          raise RemoteError.new("not_found", "no such stream") if stream.nil?
          raise RemoteError.new("denied", "stream access denied") if stream.scope != scope

          stream.link = link if link # the session that asks is the one to signal
          stream
        end

        def read(payload, scope, link)
          after, ack, limit, wait_ms = numbers(payload, "after", "ack", "limit", "wait_ms")
          raise EventStreams.invalid if ack > after || !limit.between?(1, MAX_ITEMS) || wait_ms > MAX_WAIT_MS

          @lock.synchronize { find(payload, scope, link).read(after, ack, limit, wait_ms) }
        end

        def take_input(payload, scope, link)
          number, = numbers(payload, "input")
          raise EventStreams.invalid if number < 1 || !payload.key?("value")

          begin
            entry = EventStreams.encoded(payload["value"])
          rescue ArgumentError
            raise EventStreams.invalid
          end
          @lock.synchronize { find(payload, scope, link).take_input(number, entry) }
          {}
        end

        def stop(payload, scope, link, close)
          stops = @lock.synchronize do
            begin
              stream = find(payload, scope, link)
            rescue RemoteError => e
              return {} if close && e.code == "not_found" # closing twice is not an error

              raise
            end
            @streams.delete(stream.id) if close
            stream.stop(close)
          end
          call_all(stops)
          {}
        end

        def call_all(blocks)
          blocks.each do |block|
            block.call
          rescue StandardError
            nil # the work's own; the stop still counts
          end
        end
      end
    end
  end
end
