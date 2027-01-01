# frozen_string_literal: true

require "fiddle"
require "json"

module EXT
  module IO
    # The engine's C libraries (+ext_ledger+, +ext_agenda+ and any that follows) through the one
    # interface they all have: a library opens objects, runs operations with JSON in and out, and
    # describes itself.
    #
    #   require "ext_io/engine"
    #
    #   ledger = EXT::IO::Engine::Library.new("ext_ledger") # EXT_LEDGER_LIBRARY, or libext_ledger on the loader path
    #   ledger.open("store", backend: "file", path: "/var/lib/app/graph") do |store|
    #     store.call("register", schema: { namespace: "app.jobs", version: "1" })
    #   end
    #
    # What a library can do, and what each operation takes and returns, is Library#description (its
    # +interface.json+); nothing here knows one library from another. It is plain Ruby on Fiddle,
    # which ships with Ruby (from 3.5 as a bundled gem, so a Gemfile has to name it). To run addons
    # use EXT::IO::Host, which serves their callbacks as well.
    module Engine
      # A library refused or failed: +status+ is its code by name (+invalid+, +not_found+ ...).
      class EngineError < StandardError
        attr_reader :status

        def initialize(status, action)
          @status = status
          super("#{action}: #{status}")
        end
      end

      # One library of the engine, by its prefix. May be used from several threads: a call that waits
      # lets the others run.
      class Library
        attr_reader :name
        # The library's own description: its objects, their operations, and what each takes.
        attr_reader :description

        # Loads the library from the shared library at +path+. Fiddle::DLError when it cannot be
        # loaded; EngineError +unsupported+ when it is another library or another version of the
        # interface.
        def initialize(name, path = nil)
          raise ArgumentError, "#{name.inspect} is not a library's prefix" unless name.match?(/\A[a-z][a-z0-9_]*\z/)

          @name = name
          path ||= ENV.fetch("#{name.upcase}_LIBRARY", "")
          path = default_path if path.empty?
          @library = Fiddle.dlopen(path)
          bind
          @description = run(0, "describe", {})
          return if @description["library"] == name && @description["abi_version"] == @abi_version.call

          raise EngineError.new("unsupported", name)
        end

        # Runs one of the library's own operations and returns its result.
        def call(operation, input = {})
          run(0, operation, input)
        end

        # Opens an object of +kind+, and with a block closes it after the block. A LibraryObject as a
        # value stands for its handle, and is kept open while the new object is.
        def open(kind, config = {})
          keep = config.values.grep(LibraryObject)
          config = config.transform_values { |value| value.is_a?(LibraryObject) ? value.handle : value }
          data = JSON.generate(config.merge("object" => kind))
          handle = Fiddle::Pointer.malloc(8, Fiddle::RUBY_FREE)
          check(@open.call(data, data.bytesize, handle), "open #{kind}")
          object = LibraryObject.new(self, kind, handle[0, 8].unpack1("Q"), keep)
          return object unless block_given?

          begin
            yield object
          ensure
            object.close
          end
        end

        # @private
        def run(handle, operation, input)
          data = JSON.generate(input)
          out = Fiddle::Pointer.malloc(Fiddle::SIZEOF_VOIDP, Fiddle::RUBY_FREE)
          size = Fiddle::Pointer.malloc(Fiddle::SIZEOF_SIZE_T, Fiddle::RUBY_FREE)
          out[0, Fiddle::SIZEOF_VOIDP] = "\0" * Fiddle::SIZEOF_VOIDP
          status = @call.call(handle, operation, data, data.bytesize, out, size)
          answer = out.ptr
          begin
            check(status, operation)
            return nil if answer.null?

            length = size[0, Fiddle::SIZEOF_SIZE_T].unpack1("J")
            JSON.parse(answer[0, length].force_encoding(Encoding::UTF_8), max_nesting: false)
          ensure
            @free.call(answer)
          end
        end

        # @private
        def release(handle)
          @close.call(handle)
        end

        # @private
        def check(status, action)
          return if status.zero?

          code = @code_name.call(status)
          raise EngineError.new(code.null? || code.to_s.empty? ? "unknown" : code.to_s, "#{@name} #{action}")
        end

        private

        def default_path
          case RbConfig::CONFIG["host_os"]
          when /mswin|mingw/ then "#{@name}.dll"
          when /darwin/ then "lib#{@name}.dylib"
          else "lib#{@name}.so"
          end
        end

        def bind
          pointer = Fiddle::TYPE_VOIDP
          size = Fiddle::TYPE_SIZE_T
          u64 = -Fiddle::TYPE_LONG_LONG
          @abi_version = function("abi_version", [], -Fiddle::TYPE_INT)
          @open = function("open", [pointer, size, pointer], Fiddle::TYPE_INT)
          @call = function("call", [u64, pointer, pointer, size, pointer, pointer], Fiddle::TYPE_INT)
          @close = function("close", [u64], Fiddle::TYPE_INT)
          @free = function("free", [pointer], Fiddle::TYPE_VOID)
          @code_name = function("code_name", [Fiddle::TYPE_INT], pointer)
        end

        def function(name, arguments, result)
          Fiddle::Function.new(@library["#{@name}_#{name}"], arguments, result)
        end
      end

      # An object a library opened (Library#open), closed by #close, at the end of its block, or some
      # time after nothing refers to it. May be used from several threads.
      class LibraryObject
        attr_reader :kind

        # @private
        def initialize(library, kind, handle, keep)
          @library = library
          @kind = kind
          @handle = handle
          @state = { open: true, keep: keep }
          ObjectSpace.define_finalizer(self, self.class.finalizer(library, handle, @state))
        end

        # Runs one operation and returns its result. It blocks this thread until the library answers;
        # where the operation takes +timeout_ms+, that bounds the wait. EngineError +closed+ once the
        # object is closed.
        def call(operation, input = {})
          @library.run(handle, operation, input)
        end

        # Closes the object; closing it again does nothing. EngineError +busy+ while another open
        # object is built on it, and then it stays open.
        def close
          return unless @state[:open]

          @library.check(@library.release(@handle), "close #{@kind}")
          @state[:open] = false
          @state[:keep] = []
          ObjectSpace.undefine_finalizer(self)
          nil
        end

        # @private
        def handle
          raise EngineError.new("closed", "#{@library.name} #{@kind}") unless @state[:open]

          @handle
        end

        # @private The objects this one is built on stay reachable from here, so Ruby frees them after
        # it has run.
        def self.finalizer(library, handle, state)
          proc { library.release(handle) if state[:open] }
        end
      end
    end
  end
end
