# frozen_string_literal: true

require "digest"
require "monitor"
require "ripper"

module EXT
  module IO
    module Host
      # ruby-source guests (docs/adr-source-guests.md): a tree of Ruby source run in this process.
      #
      # The host opens an ordinary engine session over an extension backend that a Source::Backend
      # serves. When the host starts, after +verify+, connect reads the tree once into memory,
      # holds what it read to the artifact's directory digest, and evaluates the tree's init.rb
      # from those bytes; its last value is the EXT::IO::Guest::Guest the session serves. Inside
      # the tree, require_relative loads the tree's own files from the same bytes (each once), and
      # only there: the tree's files are compiled as files of their own, so the refinement that
      # does it is active in them and nowhere else in this process.
      #
      # A call reports progress and calls its host as it would over standard input and output:
      # each call's link hands its progress frames and reverse requests to the engine, which checks
      # them as it checks a process's, and a reverse call's hooks run on the Ruby thread making the
      # call, inside it.
      #
      # Ruby has no boundary inside a process and one set of constants. A source guest has this
      # process's access, shares its classes and gems, stays loaded until the process ends, and
      # cannot be stopped at its deadline: its handler must watch
      # EXT::IO::Guest.current_call.remaining. Before a tree is evaluated, every file in it is
      # parsed for the classes, modules and constants it defines and the methods it defines at the
      # top level, and a tree that would define one this process already has (from the host or
      # another tree) is refused, rather than reopen it. A tree is evaluated once per process;
      # every host of it shares its Guest.
      module Source
        ENTRY = "init.rb"
        SCHEME = "ext-source://"
        MAX_SOURCE_BYTES = 16 << 20
        MAX_SOURCE_FILES = 4096
        MAX_DEPTH = 64

        INVALID = 1
        MISMATCH = 3
        CLOSED = 5
        IO_ERROR = 7
        PROTOCOL = 16

        # A tree refused, with the engine status connect fails with.
        class Refused < StandardError
          attr_reader :status

          def initialize(status, message)
            @status = status
            super(message)
          end
        end

        @lock = Monitor.new
        @trees = {}   # digest => { slash path => bytes }
        @guests = {}  # digest => the Guest its init.rb gave
        @failed = {}  # digest => why evaluating it failed: it is not evaluated again
        @claimed = {} # what a tree defines => its digest
        @loaded = {}  # ext-source:// URL => true, once evaluated

        class << self
          # The regular files below +root+, as { slash path => bytes }. Links, special files, names
          # with line breaks or not in UTF-8, and trees past the bounds are refused.
          def read_tree(root, max_bytes = MAX_SOURCE_BYTES, max_files = MAX_SOURCE_FILES)
            files = {}
            walk(root, "", 0, files, [0], max_bytes, max_files)
            files
          end

          # The directory digest of a tree read by read_tree: SHA-256 over one line
          # "./<path> <sha256 of the file>" per file, in path order, as lowercase hex.
          def directory_digest(files)
            outer = Digest::SHA256.new
            files.keys.sort.each { |path| outer << "./#{path} #{Digest::SHA256.hexdigest(files[path])}\n" }
            outer.hexdigest
          end

          # What a Ruby file defines that a later definition would clash with: "const:A::B" for a
          # class or module whose body does more than hold other classes and modules, or a constant
          # assigned, and "method:name" for a method defined at the top level (on Object).
          def declarations(code)
            tree = Ripper.sexp(code)
            return [] unless tree

            names = []
            visit(tree[1], "", names)
            names
          end

          # The Guest of the tree, evaluating it the first time this process sees it.
          def load(digest, files)
            @lock.synchronize do
              return @guests[digest] if @guests.key?(digest)
              raise Refused.new(INVALID, @failed[digest]) if @failed.key?(digest)
              raise Refused.new(INVALID, "the tree has no #{ENTRY} at its root") unless files.key?(ENTRY)

              names = files.select { |path, _| path.end_with?(".rb") }.flat_map { |_, code| declarations(utf8(code)) }.uniq
              names.each do |name|
                if @claimed.key?(name) || declared?(name)
                  raise Refused.new(INVALID, "the tree defines #{name}, which this process already has")
                end
              end
              names.each { |name| @claimed[name] = digest }
              @trees[digest] = files
              begin
                guest = evaluate(digest, ENTRY)
              rescue Exception => e # rubocop:disable Lint/RescueException - the tree's own failure
                @failed[digest] = "evaluating the tree failed: #{e.class}"
                raise Refused.new(INVALID, @failed[digest])
              end
              unless guest.is_a?(EXT::IO::Guest::Guest)
                @failed[digest] = "the tree's #{ENTRY} must end with an EXT::IO::Guest::Guest"
                raise Refused.new(INVALID, @failed[digest])
              end
              @guests[digest] = guest
            end
          end

          # require_relative from a file of a tree: +from+ is its ext-source:// path.
          def require_relative_from(from, name)
            digest, path = split(from)
            files = @trees[digest] or raise LoadError, "cannot load such file -- #{name}"
            target = resolve(File.dirname(path), name.to_s)
            target += ".rb" unless files.key?(target) || target.end_with?(".rb")
            raise LoadError, "cannot load such file -- #{name}" unless target && files.key?(target)

            @lock.synchronize do
              url = "#{SCHEME}#{digest}/#{target}"
              return false if @loaded[url]

              evaluate(digest, target)
              true
            end
          end

          private

          def walk(dir, prefix, depth, files, total, max_bytes, max_files)
            raise Refused.new(INVALID, "the tree is nested too deeply") if depth > MAX_DEPTH

            begin
              names = Dir.children(dir).sort
            rescue SystemCallError => e
              raise Refused.new(IO_ERROR, "cannot read #{dir}: #{e.class}")
            end
            names.each do |name|
              name = name.dup.force_encoding(Encoding::UTF_8)
              raise Refused.new(INVALID, "a name in the tree is not UTF-8") unless name.valid_encoding?
              raise Refused.new(INVALID, "a name in the tree has a line break") if name.match?(/[\r\n]/)

              full = File.join(dir, name)
              path = prefix + name
              stat = begin
                File.lstat(full)
              rescue SystemCallError => e
                raise Refused.new(IO_ERROR, "cannot stat #{path}: #{e.class}")
              end
              case stat.ftype
              when "directory"
                walk(full, "#{path}/", depth + 1, files, total, max_bytes, max_files)
              when "file"
                raise Refused.new(INVALID, "the tree has too many files") if files.size >= max_files

                data = File.open(full, "rb") { |f| f.read(max_bytes - total[0] + 1) } || "".b
                total[0] += data.bytesize
                raise Refused.new(INVALID, "the tree is too large") if total[0] > max_bytes

                files[path] = data
              else
                raise Refused.new(INVALID, "the tree holds a link or a special file: #{path}")
              end
            end
          end

          def utf8(code)
            code.dup.force_encoding(Encoding::UTF_8)
          end

          def const_name(ref)
            case ref&.first
            when :const_ref, :top_const_ref, :var_ref then ref[1][1]
            when :const_path_ref then [const_name(ref[1]), ref[2][1]].compact.join("::")
            end
          end

          def visit(statements, namespace, names)
            Array(statements).each do |node|
              next unless node.is_a?(Array)

              case node.first
              when :class, :module
                name = const_name(node[1]) or next
                full = node[1].first == :top_const_ref || namespace.empty? ? name : "#{namespace}::#{name}"
                body = node.first == :class ? node[3] : node[2]
                inner = body.is_a?(Array) && body.first == :bodystmt ? body[1] : []
                namespace_only = Array(inner).all? { |n| !n.is_a?(Array) || %i[class module void_stmt].include?(n.first) }
                names << "const:#{full}" unless namespace_only
                visit(inner, full, names)
              when :assign
                target = node[1]
                if target.is_a?(Array) && target.first == :var_field && target[1].is_a?(Array) && target[1].first == :@const
                  names << "const:#{namespace.empty? ? target[1][1] : "#{namespace}::#{target[1][1]}"}"
                end
              when :def
                names << "method:#{node[1][1]}" if namespace.empty? && node[1].is_a?(Array)
              end
            end
          end

          def declared?(name)
            kind, value = name.split(":", 2)
            if kind == "const"
              Object.const_defined?(value, false) || value.include?("::") && Object.const_defined?(value)
            else
              Object.private_method_defined?(value) || Object.method_defined?(value)
            end
          rescue NameError
            false
          end

          def split(url)
            raise LoadError, "not a source tree path: #{url}" unless url.start_with?(SCHEME)

            digest, path = url.delete_prefix(SCHEME).split("/", 2)
            [digest, path || ""]
          end

          # +name+ relative to the tree directory +dir+ ("." for the root), never above the tree.
          def resolve(dir, name)
            parts = dir == "." ? [] : dir.split("/")
            name.split("/").each do |part|
              next if part.empty? || part == "."
              return nil if part == ".." && parts.empty?

              part == ".." ? parts.pop : parts << part
            end
            parts.join("/")
          end

          # Compiles one file of the tree as a file of its own, with the tree's require_relative
          # active in it, and runs it at the top level.
          def evaluate(digest, path)
            url = "#{SCHEME}#{digest}/#{path}"
            @loaded[url] = true
            code = utf8(@trees[digest][path])
            RubyVM::InstructionSequence.compile(with_tree_require(code), url, url, 1).eval
          end

          # The code with `using Source::Tree;` in front of its first line of code, after the
          # comments at its head (so magic comments stay magic), on that same line.
          def with_tree_require(code)
            lines = code.lines
            index = lines.index { |l| !l.strip.empty? && !l.lstrip.start_with?("#") }
            using = "using EXT::IO::Host::Source::Tree; "
            return code + "\n#{using}" if index.nil?
            return lines.insert(index, "#{using}\n").join if lines[index].start_with?("=begin")

            lines[index] = using + lines[index]
            lines.join
          end
        end

        # Active only in the files of a tree: require_relative reads the tree's own bytes.
        module Tree
          refine Kernel do
            def require_relative(name)
              EXT::IO::Host::Source.require_relative_from(caller_locations(1, 1).first.path, name)
            end
          end
        end

        # The link of one call: its frames go to the engine through the host's native
        # frame_progress and frame_reverse, which check them as they check a process's, not to a
        # stream. A reverse call's hooks run on this thread, inside the call.
        class EngineLink < EXT::IO::Guest::Frames::Link
          def initialize(native, next_signal)
            super(nil, nil)
            @native = native
            @next_signal = next_signal
          end

          def signal(name, version, operation, payload)
            @native.frame_signal(signal_frame(@next_signal.call, name, version, operation, payload))
          end

          def write(frame)
            status = @native.frame_progress(frame)
            return if status.zero?
            raise violated if status == PROTOCOL

            raise IOError, "the engine refused the frame (status #{status})"
          end

          def round_trip(data)
            answer = @native.frame_reverse(data)
            return answer if answer.is_a?(String)
            raise violated if answer == PROTOCOL

            nil
          end
        end

        # The extension backend of one host, served through Native::Engine#extension: the engine
        # calls connect and invoke on the Ruby thread waiting for the engine call.
        class Backend
          attr_reader :error # why connect or invoke failed, for a host to report
          attr_accessor :native # the host's Native::Host, for the frames of a call

          def initialize(directory, digest, max_bytes, max_files)
            @directory = directory
            @digest = digest
            @max_bytes = max_bytes
            @max_files = max_files
            @guest = nil
            @broken = false
            @error = nil
            @lock = Mutex.new
            @signals = 0
          end

          # Each call has a link of its own, so the ids of their signals are counted here.
          def next_signal
            @lock.synchronize { "s#{@signals += 1}" }
          end

          # The descriptor as JSON, or an engine status.
          def connect
            files = Source.read_tree(@directory, @max_bytes, @max_files)
            return MISMATCH unless Source.directory_digest(files) == @digest

            @guest = Source.load(@digest, files)
            EXT::IO::Guest.encode_frame(@guest.handshake)
          rescue Refused => e
            @error = e.message
            e.status
          rescue SystemCallError => e
            @error = e.message
            IO_ERROR
          end

          # One request envelope in, the Guest's response envelope out, or an engine status.
          def invoke(request)
            return CLOSED if @broken || @guest.nil?

            link = @native && EngineLink.new(@native, method(:next_signal))
            response = @guest.invoke(EXT::IO::Guest.decode_frame(request), link)
            if link&.failure
              @error = "the engine refused a frame"
              @broken = true # the session ends, as serve would end it
              return PROTOCOL
            end
            frame = EXT::IO::Guest.encode_frame(response)
            if frame.bytesize > EXT::IO::Guest::MAX_FRAME_BYTES
              frame = EXT::IO::Guest.encode_frame({
                                                    "apiVersion" => EXT::IO::Guest::API_VERSION,
                                                    "id" => response["id"],
                                                    "error" => { "code" => "response_too_large",
                                                                 "message" => "response exceeds the frame limit" }
                                                  })
            end
            frame
          rescue Exception => e # rubocop:disable Lint/RescueException - an envelope serve would end the stream on
            @error = "#{e.class}: #{e.message}"
            @broken = true
            PROTOCOL
          end
        end
      end
    end
  end
end
