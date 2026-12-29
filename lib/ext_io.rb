# frozen_string_literal: true

# ext for Ruby: one gem, one namespace per area.
#
# Only EXT::IO::Guest (the guest SDK for ext.io.pc/v1, require "ext_io/guest") exists so far;
# +system+, +web+ and +int+ are planned. Require the area you use; requiring "ext_io" loads none
# of them.
module EXT
  module IO
  end
end
