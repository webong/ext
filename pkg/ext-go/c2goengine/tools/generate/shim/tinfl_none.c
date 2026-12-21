/* Stands in for miniz's inflate decoder (vendor/miniz/miniz_tinfl.c) in the translation: archive.c
   includes this in its place (see edits in plugin.go). The decoder is a coroutine written as a switch
   whose cases sit inside loops, which ccgo turns into gotos into blocks that Go refuses. So the
   translated store cannot inflate: a zip or gzip-compressed archive fails to install, while a plain
   tar and every other store operation work. */
#include "miniz/miniz.h"

tinfl_status tinfl_decompress(tinfl_decompressor *r, const mz_uint8 *in, size_t *in_size,
                              mz_uint8 *out_start, mz_uint8 *out_next, size_t *out_size,
                              const mz_uint32 flags) {
  (void)r;
  (void)in;
  (void)out_start;
  (void)out_next;
  (void)flags;
  *in_size = 0;
  *out_size = 0;
  return TINFL_STATUS_FAILED;
}
