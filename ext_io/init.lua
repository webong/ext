--- ext for Lua: one package, one namespace per area.
---
--- Only ext_io.guest (the guest SDK for ext.io.pc/v1) exists so far; system, web and int are
--- planned. Require the area you use (require("ext_io.guest")); requiring ext_io loads none.
return { areas = { "plugin" } }
