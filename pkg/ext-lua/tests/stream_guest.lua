-- tests/stream_source_guest as a process.
local here = (debug.getinfo(1, "S").source:match("^@(.*)[/\\][^/\\]*$")) or "."
package.path = here .. "/../?.lua;" .. here .. "/../?/init.lua;" .. package.path
require("ext_io.guest").serve(dofile(here .. "/stream_source_guest/init.lua"), io.stdin, io.stdout)
