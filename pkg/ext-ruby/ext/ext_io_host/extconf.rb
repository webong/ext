# frozen_string_literal: true

# Builds EXT::IO::Host::Native (ext_io/host/native), the extension under the Ruby host. It needs the
# Ruby headers and the C engine's ext_pledge_host.h only: the engine's shared library is loaded at run
# time. The header is found with --with-ext_pledge_host-include=DIR or --with-ext_pledge_host-dir=DIR (an
# unpacked ext-pledge release), EXT_HOST_INCLUDE, the package's own include (dist/ext-ruby carries the
# header there), or the lib/pledge/include of a checkout.
require "mkmf"

bundled = File.expand_path("../../include", __dir__)
checkout = File.expand_path("../../../../lib/pledge/include", __dir__)
dir_config("ext_pledge_host")
[ENV["EXT_HOST_INCLUDE"], bundled, checkout].compact.each do |dir|
  next unless File.file?(File.join(dir, "ext_pledge_host.h"))

  $INCFLAGS << " -I#{dir.shellescape}" # rubocop:disable Style/GlobalVars
  break
end
abort "ext_pledge_host.h was not found: pass --with-ext_pledge_host-include=DIR or set EXT_HOST_INCLUDE" unless have_header("ext_pledge_host.h")
have_library("dl", "dlopen") unless RUBY_PLATFORM.match?(/mswin|mingw|darwin/)

create_makefile("ext_io/host/native")
