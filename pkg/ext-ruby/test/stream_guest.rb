# frozen_string_literal: true

# test/testdata/stream_source_guest as a process.
$LOAD_PATH.unshift(File.expand_path("../lib", __dir__))
require "ext_io/guest"

path = File.expand_path("testdata/stream_source_guest/init.rb", __dir__)
$stdout.sync = true
EXT::IO::Guest.serve(eval(File.read(path), TOPLEVEL_BINDING, path), $stdin.binmode, $stdout.binmode) # rubocop:disable Security/Eval
