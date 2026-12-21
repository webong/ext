# miniz 3.0.2 (inflate decoder only)

Unmodified MIT-licensed sources from https://github.com/richgel999/miniz/tree/3.0.2,
in `miniz/`. Only the inflate decoder (`tinfl`) is vendored: the package store
uses it to read zip and gzip-compressed tar archives (`src/archive.c`). The
adjacent `miniz/LICENSE` is included in source and binary distributions.

SHA-256:

- `miniz/miniz_tinfl.c`: `9b7edc1fab708166e10f5e90a618a91c95a91496c4692e38160fdae810c1149a`
- `miniz/miniz_tinfl.h`: `040aad2d9ca23c487652c150277d950be12e72c5453ae1f7c6713ed2efd16b4e`
- `miniz/miniz_common.h`: `8b60e76e726dfcf41a338c3a4c54c70038041a21e6314aa54fd3b7f729ea3412`
- `miniz/LICENSE`: `0115478d567121238cf6cc1c0c361926cf07a49d9e4c9e66da97fac6a01646b3`

`miniz/miniz.h` and `miniz/miniz_export.h` are not upstream files. Upstream
assembles the first from all of its parts and generates the second; here they
are two short headers written for this tree, which give `miniz_tinfl.c` the
declarations it includes.

`src/archive.c` includes `miniz_tinfl.c` into its own translation unit with
`MINIZ_NO_MALLOC`, `MINIZ_NO_STDIO` and `MINIZ_NO_TIME` set and with each of the
four functions it defines renamed `ext_host_private_tinfl_*`, so the decoder
adds no source file to a build and cannot collide with a consumer's miniz or
zlib. The gzip and zip containers, their CRC-32 and the tar
format are engine code, not miniz.
