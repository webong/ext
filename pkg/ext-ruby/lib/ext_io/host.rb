# frozen_string_literal: true

# Host SDK for ext.io.pc/v1: runs plugins through the C engine (lib/pledge).
#
#   require "ext_io/host"
#
#   engine = EXT::IO::Host::Engine.new        # EXT_HOST_LIBRARY, or libext_pledge_host on the loader path
#   engine.process(descriptor, "/opt/plugins/echo/1.0.0/echo") do |host|
#     host.start
#     host.call({ "name" => "ext.echo", "version" => "v1" }, "echo", { "value" => 7 })
#   end
#
# The engine does the work a host must get right: admission, the handshake check against the
# descriptor, request and response validation, deadlines and the session's lifecycle. This file
# only moves bytes and policy decisions across a native extension, EXT::IO::Host::Native, which
# loads the engine's shared library (libext_pledge_host) at run time and releases the global VM lock
# around every call that can block. Requiring "ext_io/guest" (the guest) never loads either.
#
# Guests may be JSON-line child processes (Engine#process), libraries that export the C ABI of
# ext_pledge_guest.h (Engine#shared_library), or trees of Ruby source run in this process
# (Engine#source, runtime ruby-source). Native code in a shared library and Ruby in a source tree
# run inside this process with its full access.

require "json"
require "ext_io/guest" # the ext-io gem, or lib/ beside this file in a checkout

module EXT
  module IO
    module Host
      RemoteError = EXT::IO::Guest::RemoteError

      # A host failure: the engine's status by name (+status+: "denied", "closed" ...), its number
      # (+code+) and what was being done (+action+).
      class HostError < StandardError
        attr_reader :code, :status, :action

        def initialize(code, status, action = "")
          @code = code
          @status = status
          @action = action
          super("ext host: #{action.empty? ? "" : "#{action}: "}#{status}")
        end
      end

      require "ext_io/host/native"
      require "ext_io/host/source"
      require "ext_io/host/stream"

      ABI_VERSION = Native::ABI_VERSION
      STATUS_NAMES = Native::STATUS_NAMES

      LIBRARY_NAMES = if Gem.win_platform?
                        ["ext_pledge_host.dll"]
                      elsif RUBY_PLATFORM.include?("darwin")
                        ["libext_pledge_host.dylib"]
                      else
                        ["libext_pledge_host.so"]
                      end.freeze

      # A policy for the extension: +decide+ gets the decoded JSON and returns truthy to allow.
      def self.policy(decide)
        return nil if decide.nil?
        raise ArgumentError, "a policy must respond to call" unless decide.respond_to?(:call)

        ->(json) { decide.call(JSON.parse(json)) ? true : false }
      end

      def self.encode(value)
        value.is_a?(String) ? value : JSON.generate(value)
      end

      # The C engine, loaded from +path+, +EXT_HOST_LIBRARY+, or libext_pledge_host on the loader path.
      # Raises LoadError when no library loads or its ABI is not this extension's. An engine is
      # never unloaded.
      class Engine
        def initialize(path = nil)
          path ||= ENV.fetch("EXT_HOST_LIBRARY", nil)
          if path && !path.empty?
            @engine = Native::Engine.open(path)
            return
          end
          error = nil
          LIBRARY_NAMES.each do |name|
            @engine = Native::Engine.open(name)
            return
          rescue LoadError => e
            error = e
          end
          raise LoadError, "the ext engine library was not found: set EXT_HOST_LIBRARY to libext_pledge_host, or pass its path (#{error&.message})"
        end

        # Acquire the C package writer for an Ext home (not its packages dir).
        # With a block, return its value and release in ensure, including on error.
        def package_writer(root)
          writer = @engine.package_writer(JSON.generate({"object" => "package_writer", "root" => root.to_s}))
          return writer unless block_given?

          begin
            yield writer
          ensure
            writer.close
          end
        end

        # Open a publishing, consuming, or discovery handle. Native peer option keys
        # follow the described interface. The directory of live peers is the caller's:
        # answer each peer_directory event ({operation, input}) with the operation's
        # result. With a block, always release the handle when the block exits.
        def peer(mode:, **options)
          config = options.merge(object: "peer", mode: mode)
          peer = Peer.new(@engine.peer(JSON.generate(config)))
          return peer unless block_given?

          begin
            yield peer
          ensure
            peer.close
          end
        end

        # A host for a JSON-line guest started as +executable+ (an absolute path, no shell).
        # +environment+ is a list of NAME=value entries added to a scrubbed base of PATH; the
        # child's stderr is kept up to +stderr_bytes+ (Host#stderr). +verify+ sees the descriptor
        # before the child starts and +authorize+ each validated request; each returns truthy to
        # allow, and an exception denies. Neither may block or use this host. With a block, yields
        # the host and destroys it afterwards.
        #
        # +sandbox+ confines the guest, and everything it starts, to a grant before it runs: a Hash
        # <tt>{ "grant" => {...} }</tt> with the fields of a confined launch (lib/pledge/services.md).
        # The guest then gets only the environment named here and in the grant, no PATH. Nothing runs
        # unconfined instead: a grant this machine cannot enforce raises HostError +unsupported+, one that
        # does not let the guest itself run +denied+, a malformed one +invalid+. Session#boundary says
        # what confines it.
        def process(descriptor, executable, arguments: [], environment: [], working_directory: nil,
                    stderr_bytes: 4096, verify: nil, authorize: nil, sandbox: nil, &block)
          native = @engine.process(Host.encode(descriptor), executable.to_s, arguments.map(&:to_s),
                                   environment.map(&:to_s), working_directory&.to_s, stderr_bytes,
                                   Host.policy(verify), Host.policy(authorize))
          begin
            native.confine(Host.encode(sandbox)) unless sandbox.nil?
          rescue StandardError
            native.destroy
            raise
          end
          Host.open(native, &block)
        end

        # A host for a guest library that exports the C ABI of ext_pledge_guest.h. +path+ is an absolute
        # path to a verified, revision-specific artifact; it is loaded when the host starts, after
        # +verify+, and is never unloaded.
        def shared_library(descriptor, path, verify: nil, authorize: nil, &block)
          native = @engine.shared_library(Host.encode(descriptor), path.to_s, Host.policy(verify), Host.policy(authorize))
          Host.open(native, &block)
        end

        # A host for a ruby-source guest (docs/adr-source-guests.md): a tree of Ruby source run in
        # this process. +directory+ is the tree's absolute path and +digest+ its directory digest
        # (64 lowercase hexadecimal digits, a tree artifact's sha256). When the host starts, after
        # +verify+, the tree is read once into memory, held to the digest, and its init.rb
        # evaluated from those bytes; its last value is the EXT::IO::Guest::Guest this host serves,
        # and require_relative inside the tree reads the tree's own files. The guest has this
        # process's access, shares its classes and gems, is never unloaded and must watch its own
        # deadline; a tree that would define a class, module, constant or top-level method this
        # process already has is refused. A tree is evaluated once per process, and every host of
        # it shares its Guest.
        def source(descriptor, directory, digest, verify: nil, authorize: nil,
                   max_source_bytes: Source::MAX_SOURCE_BYTES, max_source_files: Source::MAX_SOURCE_FILES, &block)
          directory = directory.to_s
          raise ArgumentError, "the tree must be an absolute path" unless File.absolute_path?(directory)
          raise ArgumentError, "the digest must be 64 lowercase hexadecimal digits" unless digest.to_s.match?(/\A[0-9a-f]{64}\z/)
          unless max_source_bytes.between?(1, 1 << 30) && max_source_files.between?(1, 1_000_000)
            raise ArgumentError, "the bounds are out of range"
          end

          backend = Source::Backend.new(directory, digest.to_s, max_source_bytes, max_source_files)
          native = @engine.extension(Host.encode(descriptor), backend, Host.policy(verify), Host.policy(authorize))
          backend.native = native
          Host.open(native, &block)
        end

        # The directory digest of a tree on disk, as the engine computes it: 64 lowercase
        # hexadecimal digits, what a manifest records as a tree artifact's sha256.
        def directory_digest(directory)
          @engine.directory_digest(directory.to_s)
        end

        # @private
        def native_registry
          @engine.registry
        end
      end

      # A live peer handle. Drain events on the Ruby thread and answer policy and
      # invocation tickets there. Stop a publisher and wait for its closed state
      # before releasing it to guarantee withdrawal from the shared ledger.
      class Peer
        def initialize(native)
          @native = native
        end

        def start(**options)
          call("start", options)
        end

        def status
          call("status")
        end

        def events(timeout_ms: 0, max: 64)
          call("events", {timeout_ms: timeout_ms, max: max})
        end

        # Supply payload (nil for an approved review or renewal) or a structured
        # error. An invocation's payload is the complete response envelope.
        def answer(ticket:, **answer)
          call("answer", answer.merge(ticket: ticket))
        end

        def stop
          call("stop")
        end

        def close
          @native.close
        end

        private

        def call(operation, input = {})
          JSON.parse(@native.call(operation, JSON.generate(input)))
        end
      end

      # One reverse request a plugin made, for the hook that serves it: +request+ is the Request as a
      # Hash (apiVersion, id, plugin, contract, operation, surface, deadline, payload and, for a
      # call-scoped request, parent), +remaining+ the seconds left to it.
      ReverseCall = Struct.new(:request, :remaining)

      def self.reverse_authorize(authorize)
        raise ArgumentError, "authorize must respond to call" unless authorize.respond_to?(:call)

        ->(json, ms) { authorize.call(ReverseCall.new(JSON.parse(json), ms / 1000.0)) ? true : false }
      end

      def self.reverse_handle(handle)
        raise ArgumentError, "handle must respond to call" unless handle.respond_to?(:call)

        lambda do |json, ms|
          [false, JSON.generate(handle.call(ReverseCall.new(JSON.parse(json), ms / 1000.0)))]
        rescue RemoteError => e
          error = { "code" => e.code, "message" => e.message }
          error["retryAfterMilliseconds"] = e.retry_after_ms if e.retry_after_ms && e.retry_after_ms != 0
          [true, JSON.generate(error)]
        end
      end

      def self.bounds(timeout, max_payload_bytes, max_in_flight)
        [timeout.nil? ? 0 : [(timeout * 1000).to_i, 1].max, Integer(max_payload_bytes), Integer(max_in_flight)]
      end

      # A guest registry (ext_registry_* in ext_pledge_host.h): a reverse call one guest makes is served by
      # a forward call to another guest, along an edge declared with #route. An undeclared edge is
      # refused with reverse_undeclared, an unregistered target with reverse_unavailable, and a call
      # that would re-enter a host already on its call chain with denied; the target's answer passes
      # through unchanged. A host is a source once Session#attach names the registry, and a target
      # once #register names a contract it serves; it leaves the registry when it is destroyed. The
      # registry keeps its targets alive, and a source keeps its registry alive. Failures raise
      # HostError.
      class Registry
        def initialize(engine)
          @native = engine.native_registry
        end

        # @private
        attr_reader :native

        # Names +session+ (started, and listing the contract) as the one serving +contract+.
        def register(contract, session)
          @native.register(fetch(contract, "name").to_s, fetch(contract, "version").to_s, session.native)
          nil
        end

        # Removes the contract and waits for the forward calls routed to its host.
        def unregister(contract)
          @native.unregister(fetch(contract, "name").to_s, fetch(contract, "version").to_s)
          nil
        end

        # A reverse call of +from+ ({name, version, operation}) is served by a call of +to+.
        def route(from, to)
          names = [from, to].flat_map { |e| %w[name version operation].map { |k| fetch(e, k).to_s } }
          @native.route(*names)
          nil
        end

        private

        def fetch(hash, key)
          hash.fetch(key) { hash.fetch(key.to_sym) }
        end
      end

      def self.open(native, &block)
        host = Session.new(native)
        return host unless block

        begin
          yield host
        ensure
          host.close
          host.destroy
        end
      end

      # One session with one plugin. Use Engine#process or Engine#shared_library.
      #
      # Calls may come from several threads, and run without the global VM lock; the engine
      # serializes them for a process or a shared library. An interrupt that raises (Thread#raise,
      # Thread#kill) cancels the call in progress; a signal trap or a child exiting does not. +close+ aborts; +destroy+ frees the host once no call is
      # running, and garbage collection frees an unreachable one.
      class Session
        def initialize(native)
          @native = native
        end

        # @private
        attr_reader :native

        # Offers the plugin the operations its descriptor lists under "reverse", before #start.
        # +authorize+ and +handle+ are called with a ReverseCall; +handle+ returns a JSON value (nil
        # is null), or raises RemoteError for an error the plugin receives as it is; any other
        # exception reaches it as operation_failed. They run on the thread of a call that waits on
        # this host (the engine's caller-thread mode), one at a time, and must not use this host. A
        # request made between calls waits for the next call or #serve_reverse. Zero bounds use the
        # defaults (30 s, 1 MiB, 4).
        def serve(authorize:, handle:, timeout: nil, max_payload_bytes: 0, max_in_flight: 0)
          @native.serve(Host.reverse_authorize(authorize), Host.reverse_handle(handle),
                        *Host.bounds(timeout, max_payload_bytes, max_in_flight))
          nil
        end

        # Serves the reverse requests made between calls on this thread: true once it served one,
        # false when none came within +timeout+ seconds.
        def serve_reverse(timeout = 3.0)
          @native.serve_reverse(timeout)
        end

        # Makes this host a source of +registry+, in place of #serve and before #start: its plugin's
        # reverse calls are served by forward calls to the hosts registered there, along the declared
        # edges, after +authorize+ allowed them.
        def attach(registry, authorize:, timeout: nil, max_payload_bytes: 0, max_in_flight: 0)
          raise ArgumentError, "registry must be a Registry" unless registry.is_a?(Registry)

          @native.attach(registry.native, Host.reverse_authorize(authorize),
                         *Host.bounds(timeout, max_payload_bytes, max_in_flight))
          nil
        end

        # Starts the guest and checks its handshake against the descriptor. Timeouts are seconds.
        def start(timeout = 3.0)
          @native.start(timeout)
          nil
        end

        # Calls an operation and returns its payload (nil when it has none). A domain error raises
        # RemoteError; a host failure raises HostError.
        #
        # With a block (or +progress:+, anything that responds to call), an operation that declares
        # progress reports its events to it as they come, each a Hash ("kind", and "stream",
        # "text", "completed", "total" or "dropped"), on this thread and before the call returns;
        # the last one counts the events the limits dropped. +events_per_second+ and
        # +bytes_per_second+ bound them (zero is the engine's defaults, 50 and 65536). What the
        # block raises stops its events and is raised once the call has returned.
        def call(contract, operation, payload = nil, timeout: 3.0, progress: nil, events_per_second: 0,
                 bytes_per_second: 0, &block)
          request = { "contract" => { "name" => fetch(contract, "name"), "version" => fetch(contract, "version") },
                      "operation" => operation }
          request["payload"] = payload unless payload.nil?
          progress ||= block
          deliver = progress && ->(event) { progress.call(JSON.parse(event)) }
          response = JSON.parse(@native.call_json(JSON.generate(request), timeout, operation.to_s, deliver,
                                                  Integer(events_per_second), Integer(bytes_per_second)))
          error = response["error"]
          if error
            raise RemoteError.new(error["code"].to_s, error["message"].to_s,
                                  retry_after_ms: error["retryAfterMilliseconds"])
          end
          response["payload"]
        end

        # Starts an event stream of the guest (+ext.stream/v2+) and returns the Stream; with a block,
        # yields it and detaches it afterwards.
        #
        # +parameters+ is what the guest opens it with, any JSON value. +call_timeout+ seconds (at
        # least 2) bound each call to the guest; one that runs past them ends the session, as any call
        # does. +poll+ is how long a read waits for the guest's signal before it asks again. The
        # guest's signals need no #serve.
        def open_stream(parameters = nil, call_timeout: 30.0, poll: 5.0, &block)
          stream({ "parameters" => parameters }, call_timeout, poll, &block)
        end

        # Reads a stream on after item +after+, on this session or a new one, with the +id+ and +input+
        # of its Position. When it did not survive, the first read is +not_found+.
        def resume_stream(id, after: 0, input: 0, call_timeout: 30.0, poll: 5.0, &block)
          stream({ "id" => id, "after" => after, "input" => input }, call_timeout, poll, &block)
        end

        # Sends a complete request envelope (a JSON String) and returns the response envelope.
        def invoke(request, timeout: 3.0)
          @native.invoke(request, timeout)
        end

        # Stops admission and waits for the calls in flight; a timeout reopens admission.
        def drain(timeout = 3.0)
          @native.drain(timeout)
          nil
        end

        # Aborts the session; calls in flight end with "closed". Harmless after destroy.
        def close
          @native.close
        end

        # "created", "ready", "draining", "closed" or "failed".
        def state
          @native.state
        end

        # What a process guest wrote to stderr, bounded and untrusted (a binary String).
        def stderr
          @native.stderr
        end

        # What confines the guest of a started host, as a Hash: the report of its sandbox, or
        # <tt>{"boundary" => "process"}</tt> for a guest with the user's whole authority and
        # <tt>{"boundary" => "in-process"}</tt> for a library in this process.
        def boundary
          JSON.parse(@native.boundary)
        end

        # Frees the host. Once is enough; again is harmless.
        def destroy
          @native.destroy
        end

        def destroyed?
          @native.destroyed?
        end

        private

        def stream(config, call_timeout, poll)
          config["call_timeout_ms"] = (call_timeout * 1000).to_i
          config["poll_ms"] = (poll * 1000).to_i
          stream = Stream.new(@native.open_stream(JSON.generate(config)))
          return stream unless block_given?

          begin
            yield stream
          ensure
            stream.detach
          end
        end

        def fetch(contract, key)
          contract.fetch(key) { contract.fetch(key.to_sym) }
        end
      end
    end
  end
end
