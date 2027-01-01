# frozen_string_literal: true

# EXT::IO::Engine on lib/ledger and lib/agenda: the cases every language's binding runs
# (lib/<library>/testdata/binding/v1/cases.json). scripts/library-cases.sh builds both and runs it.
require "minitest/autorun"
require "tmpdir"
$LOAD_PATH.unshift File.expand_path("../lib", __dir__)
require "ext_io/engine"

class EngineTest < Minitest::Test
  Engine = EXT::IO::Engine

  def library(name)
    variable = "#{name.upcase}_LIBRARY"
    if ENV[variable].to_s.empty?
      flunk "#{variable} is required" if ENV["EXT_LIBRARY_REQUIRED"]
      skip "set #{variable}, or run scripts/library-cases.sh"
    end
    Engine::Library.new(name)
  end

  def matches?(want, got)
    case want
    when Hash
      got.is_a?(Hash) && (!want.empty? || got.empty?) && want.all? { |k, v| got.key?(k) && matches?(v, got[k]) }
    when Array
      got.is_a?(Array) && want.size == got.size && want.zip(got).all? { |w, g| matches?(w, g) }
    else want == got
    end
  end

  def step(library, objects, directory, step)
    input = (step["input"] || {}).dup
    (step["objects"] || {}).each { |member, name| input[member] = objects[name] }
    (step["paths"] || {}).each { |member, name| input[member] = File.join(directory, name) }
    if step["open"]
      objects[step["as"]] = library.open(step["open"], input)
      nil
    elsif step["close"]
      objects[step["close"]].close
    else
      (step["on"] ? objects[step["on"]] : library).call(step["call"], input)
    end
  end

  def run_cases(name)
    library = library(name)
    path = File.expand_path("../../../lib/#{name.delete_prefix("ext_")}/testdata/binding/v1/cases.json", __dir__)
    JSON.parse(File.read(path, encoding: "UTF-8"))["cases"].each do |test|
      Dir.mktmpdir do |directory|
        objects = {}
        test["steps"].each do |s|
          what = "#{test["name"]}: #{s}"
          if s["code"]
            error = assert_raises(Engine::EngineError, what) { step(library, objects, directory, s) }
            assert_equal s["code"], error.status, what
          else
            got = step(library, objects, directory, s)
            assert matches?(s["expect"], got), "#{what}\ngot #{got}" if s.key?("expect")
          end
        end
      end
    end
  end

  def test_the_ledger_cases = run_cases("ext_ledger")
  def test_the_agenda_cases = run_cases("ext_agenda")

  def test_a_call_that_waits_holds_up_no_other_thread
    ledger = library("ext_ledger")
    ledger.open("store", backend: "memory") do |store|
      store.call("register", schema: { namespace: "test.threads", version: "1" })
      ledger.open("watch", store: store, buffer: 8) do |watch|
        writer = Thread.new do
          sleep 0.1
          store.call("apply", transaction: { namespace: "test.threads", vertices: [{ id: "a", kind: "test.threads/node" }] })
        end
        assert_equal 1, watch.call("next", timeout_ms: 10_000)["cursor"]
        writer.join
      end
    end
  end

  def test_what_cannot_be_loaded
    assert_raises(Fiddle::DLError) { Engine::Library.new("ext_ledger", "/does/not/exist/libext_ledger.so") }
    assert_raises(ArgumentError) { Engine::Library.new("../ext_ledger") }
  end
end
