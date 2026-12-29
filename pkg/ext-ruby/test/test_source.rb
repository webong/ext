# frozen_string_literal: true

# ruby-source guests (docs/adr-source-guests.md): EXT::IO::Host::Engine#source evaluates a tree of
# Ruby source in this process, held to the tree's digest.
#
# It needs the native extension on the load path (scripts/ext-ruby-host.sh builds it) and the
# engine's shared library (EXT_HOST_LIBRARY). It runs every case of
# lib/pledge/testdata/v1/host-cases.json on test/testdata/source_guest, then what a source guest
# adds: the digest, the tree's bounds and links, require_relative inside the tree, one evaluation
# per tree, and the refusal of a tree that would redefine what this process has. Without them
# these tests are skipped, or fail when EXT_HOST_REQUIRED=1.
require_relative "helper"
require "fileutils"
require "securerandom"
require "tmpdir"

class SourceTest < Minitest::Test
  include TestHelper

  REQUIRED = ENV["EXT_HOST_REQUIRED"] == "1"

  TREE = File.expand_path("testdata/source_guest", __dir__)
  CONTRACT = { "name" => "ext.conformance", "version" => "v1" }.freeze

  def setup
    why = begin
      require "ext_io/host"
      ENV.fetch("EXT_HOST_LIBRARY", "").empty? ? "set EXT_HOST_LIBRARY, or run scripts/host-cases.sh" : nil
    rescue LoadError => e
      "the native extension did not load (scripts/ext-ruby-host.sh builds it): #{e.message}"
    end
    raise why if why && REQUIRED
    skip why if why
    @engine = (@@engine ||= EXT::IO::Host::Engine.new) # rubocop:disable Style/ClassVars
    @descriptor = fixture("descriptor.json")
    @roots = []
  end

  def teardown
    (@roots || []).each { |root| FileUtils.rm_rf(root) }
  end

  def tree(files)
    root = Dir.mktmpdir("ext-ruby-source-")
    @roots << root
    files.each do |path, text|
      full = File.join(root, path)
      FileUtils.mkdir_p(File.dirname(full))
      File.binwrite(full, text)
    end
    root
  end

  # A tree whose echo answers +body+ (with payload bound), defined in its init.rb.
  def probe(body, extra = {})
    code = <<~RUBY
      # frozen_string_literal: true
      EXT::IO::Guest::Guest.new(
        {
          "apiVersion" => "ext.io.pc/v1",
          "identity" => { "id" => "ext/conformance", "revision" => "fixture-1" },
          "contracts" => [{ "name" => "ext.conformance", "version" => "v1", "operations" => [
            { "name" => "echo" }, { "name" => "wait" }, { "name" => "private-error" }, { "name" => "public-error" }
          ] }]
        }
      ) do |_contract, _operation, payload|
        #{body}
      end
    RUBY
    tree({ "init.rb" => code }.merge(extra))
  end

  def start(root, digest = nil, **options)
    h = @engine.source(@descriptor, root, digest || @engine.directory_digest(root), **options)
    h.start(5.0)
    [h, "ok"]
  rescue EXT::IO::Host::HostError => e
    h&.destroy
    [nil, e.status]
  end

  # Puts require_relative(+name+) in the init.rb of +root+, after its magic comment.
  def with_require(root, name)
    init = File.join(root, "init.rb")
    File.write(init, File.read(init).sub("\n", "\nrequire_relative #{name.inspect}\n"))
  end

  def echo(h, payload = {})
    h.call(CONTRACT, "echo", payload)
  end

  def test_host_cases
    spec = fixture("host-cases.json")
    descriptor = fixture(spec["descriptor"])
    digest = @engine.directory_digest(TREE)
    spec["cases"].each do |c|
      d = JSON.parse(JSON.generate(descriptor))
      d["identity"]["revision"] = c["revision"] if c["revision"]
      opts = {}
      opts[:verify] = ->(_) { false } if c["verify"] == "deny"
      opts[:authorize] = ->(_) { false } if c["authorize"] == "deny"
      h = @engine.source(d, TREE, digest, **opts)
      begin
        got = begin
          h.start(5.0)
          "ok"
        rescue EXT::IO::Host::HostError => e
          e.status
        end
        assert_equal c.fetch("start", "ok"), got, "#{c["name"]}: start"
        next unless got == "ok"

        c.fetch("steps", []).each_with_index do |step, i|
          if step["close"]
            h.close
          elsif step.key?("state")
            assert_equal step["state"], h.state, "#{c["name"]}: step #{i}"
          else
            run_call(h, spec["contract"], "#{c["name"]}: step #{i} (#{step["call"]})", step)
          end
        end
      rescue Minitest::Assertion => e
        raise Minitest::Assertion, "#{c["name"]}: #{e.message}"
      ensure
        h.destroy
      end
    end
  end

  def run_call(h, contract, where, step)
    outcome, value = "result", nil
    begin
      value = h.call(contract, step["call"], step["payload"], timeout: step.fetch("timeoutMs", 3000) / 1000.0)
    rescue EXT::IO::Host::RemoteError => e
      outcome, value = "error", e
    rescue EXT::IO::Host::HostError => e
      outcome, value = "status", e.status
    end
    if step["fails"]
      refute_equal "result", outcome, "#{where} succeeded with #{value.inspect}"
    elsif step.key?("result")
      assert_equal ["result", step["result"]], [outcome, value], where
    elsif step.key?("error")
      assert_equal "error", outcome, "#{where}: #{value.inspect}"
      want = step["error"]
      assert_equal [want["code"], want["message"], want.fetch("retryAfterMilliseconds", 0)],
                   [value.code, value.message, value.retry_after_ms || 0], where
    else
      assert_equal "status", outcome, "#{where}: #{value.inspect}"
      assert_includes Array(step["status"]), value, where
    end
  end

  def test_the_digest_is_the_engines
    digest = @engine.directory_digest(TREE)
    assert_match(/\A[0-9a-f]{64}\z/, digest)
    assert_equal digest, EXT::IO::Host::Source.directory_digest(EXT::IO::Host::Source.read_tree(TREE))
  end

  def test_a_tree_that_is_not_its_digest_does_not_start
    digest = @engine.directory_digest(TREE)
    other = (digest[0] == "0" ? "1" : "0") + digest[1..]
    assert_equal "mismatch", start(TREE, other)[1]
  end

  def test_the_tree_is_read_when_the_host_starts
    root = probe("1")
    h = @engine.source(@descriptor, root, @engine.directory_digest(root))
    File.write(File.join(root, "init.rb"), "\n# changed\n", mode: "a")
    error = assert_raises(EXT::IO::Host::HostError) { h.start(5.0) }
    assert_equal "mismatch", error.status
  ensure
    h&.destroy
  end

  def test_the_arguments_are_checked
    digest = @engine.directory_digest(TREE)
    assert_raises(ArgumentError) { @engine.source(@descriptor, "relative/tree", digest) }
    assert_raises(ArgumentError) { @engine.source(@descriptor, TREE, "abc") }
    assert_raises(ArgumentError) { @engine.source(@descriptor, TREE, digest.upcase) }
  end

  def test_a_tree_without_a_guest_does_not_start
    assert_equal "invalid", start(tree("main.rb" => "1"))[1]
    assert_equal "invalid", start(tree("init.rb" => "1"))[1]
    assert_equal "invalid", start(tree("init.rb" => "raise 'broken'"))[1]
    assert_equal "invalid", start(tree("init.rb" => "this is not ) Ruby"))[1]
  end

  def test_the_tree_is_bounded
    root = probe("1", "data.txt" => "-" * 4096)
    assert_equal "invalid", start(root, max_source_bytes: 4096)[1]
    assert_equal "invalid", start(root, max_source_files: 1)[1]
    h, status = start(root)
    assert_equal "ok", status
    h.destroy
  end

  def test_links_in_the_tree_are_refused
    skip "symbolic links need privileges on Windows" if Gem.win_platform?
    root = probe("1")
    digest = @engine.directory_digest(root)
    File.symlink("init.rb", File.join(root, "link.rb"))
    assert_equal "invalid", start(root, digest)[1]
  end

  def test_require_relative_reads_the_tree
    tag = SecureRandom.hex(4)
    root = probe("{ 'value' => ExtSourceTest#{tag}::Lib.value, 'again' => require_relative('lib/lib') }",
                 "lib/lib.rb" => "module ExtSourceTest#{tag}; module Lib\n" \
                                 "def self.value = require_relative('../data/value') && ExtSourceTest#{tag}::VALUE\nend; end",
                 "data/value.rb" => "module ExtSourceTest#{tag}; VALUE = 'from the tree'; end")
    with_require(root, "lib/lib")
    h, status = start(root)
    assert_equal "ok", status
    assert_equal({ "value" => "from the tree", "again" => false }, echo(h))
  ensure
    h&.destroy
  end

  def test_the_tree_require_relative_stays_in_the_tree
    # Started trees leave this file's require_relative as Ruby's: relative to this file, on disk.
    start(probe("1")).first&.destroy
    error = assert_raises(LoadError) { require_relative "testdata/does-not-exist" }
    assert_includes error.message, File.join(__dir__, "testdata/does-not-exist")
  end

  def test_a_tree_is_evaluated_once_per_process
    tag = SecureRandom.hex(4)
    root = probe("ExtSourceCount#{tag}::N[0] += 1", "count.rb" => "module ExtSourceCount#{tag}; N = [0]; end")
    with_require(root, "count")
    a, = start(root)
    b, = start(root)
    assert_equal 1, echo(a)
    assert_equal 2, echo(b)
  ensure
    a&.destroy
    b&.destroy
  end

  def test_a_tree_that_would_redefine_is_refused
    tag = SecureRandom.hex(4)
    shared = "class ExtSourceClash#{tag}; def x = 1; end"
    a, status = start(probe("1", "shared.rb" => shared))
    assert_equal "ok", status
    assert_equal "invalid", start(probe("2", "shared.rb" => "#{shared} # another tree"))[1], "a class another tree defines"
    assert_equal "invalid", start(tree("init.rb" => "class String; def x = 1; end; 1"))[1], "a class this process has"
    assert_equal "invalid", start(tree("init.rb" => "def puts(*) = nil; 1"))[1], "a method this process has"
  ensure
    a&.destroy
  end

  # A module that only holds other classes and modules is a namespace two trees may share; one
  # with anything else in it (here Y) is claimed.
  def test_declarations_are_found
    names = EXT::IO::Host::Source.declarations(<<~RUBY)
      module A
        class B < C; def x; end; end
        module Only; class Inner; X = 1; end; end
        Y = 2
      end
      def top; end
    RUBY
    assert_equal %w[const:A const:A::B const:A::Only::Inner const:A::Only::Inner::X const:A::Y method:top].sort, names.sort
  end

  def test_a_guest_watches_its_own_deadline
    h, = start(TREE)
    assert_raises(EXT::IO::Host::HostError, EXT::IO::Host::RemoteError) { h.call(CONTRACT, "wait", nil, timeout: 0.1) }
  ensure
    h&.destroy
  end
end
