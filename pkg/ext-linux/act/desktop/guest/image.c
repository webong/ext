#include "guest.h"

#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <jpeglib.h>
#include <png.h>

ext_desktop_status image_png(const ext_desktop_image *image, size_t max_bytes, uint8_t **data, size_t *size) {
  png_image png = {.version = PNG_IMAGE_VERSION, .width = (png_uint_32)image->width, .height = (png_uint_32)image->height,
                   .format = PNG_FORMAT_RGBA, .flags = PNG_IMAGE_FLAG_FAST};
  png_alloc_size_t length = max_bytes;
  if (!(*data = malloc(max_bytes))) return EXT_DESKTOP_LIMIT;
  if (png_image_write_to_memory(&png, *data, &length, 0, image->pixels, 0, NULL)) {
    *size = length;
    return EXT_DESKTOP_OK;
  }
  free(*data);
  *data = NULL;
  /* It gives the length it needed when the space was the only problem. */
  return length > max_bytes ? EXT_DESKTOP_LIMIT : EXT_DESKTOP_UNAVAILABLE;
}

struct failure {
  struct jpeg_error_mgr base;
  jmp_buf back;
};
static void fail(j_common_ptr info) { longjmp(((struct failure *)info->err)->back, 1); }

static bool encode(const uint8_t *rgb, int width, int height, uint8_t **data, unsigned long *size) {
  struct jpeg_compress_struct jpeg;
  struct failure failure;
  jpeg.err = jpeg_std_error(&failure.base);
  failure.base.error_exit = fail;
  if (setjmp(failure.back)) {
    jpeg_destroy_compress(&jpeg);
    return false;
  }
  jpeg_create_compress(&jpeg);
  jpeg_mem_dest(&jpeg, data, size);
  jpeg.image_width = (JDIMENSION)width;
  jpeg.image_height = (JDIMENSION)height;
  jpeg.input_components = 3;
  jpeg.in_color_space = JCS_RGB;
  jpeg_set_defaults(&jpeg);
  jpeg_set_quality(&jpeg, 80, TRUE);
  jpeg_start_compress(&jpeg, TRUE);
  while (jpeg.next_scanline < jpeg.image_height) {
    JSAMPROW row = (JSAMPROW)(rgb + (size_t)jpeg.next_scanline * (size_t)width * 3);
    jpeg_write_scanlines(&jpeg, &row, 1);
  }
  jpeg_finish_compress(&jpeg);
  jpeg_destroy_compress(&jpeg);
  return true;
}

/* Averages the pixels under each output pixel. A desktop is opaque, so alpha is left out. */
static void shrink(const ext_desktop_image *image, uint8_t *rgb, int width, int height) {
  for (int y = 0; y < height; y++) {
    int top = (int)((int64_t)y * image->height / height), bottom = (int)((int64_t)(y + 1) * image->height / height);
    for (int x = 0; x < width; x++) {
      int left = (int)((int64_t)x * image->width / width), right = (int)((int64_t)(x + 1) * image->width / width);
      uint64_t sum[3] = {0}, count = (uint64_t)(right - left) * (uint64_t)(bottom - top);
      for (int v = top; v < bottom; v++) {
        const uint8_t *p = image->pixels + 4 * ((size_t)v * (size_t)image->width + (size_t)left);
        for (int u = left; u < right; u++, p += 4)
          for (int c = 0; c < 3; c++) sum[c] += p[c];
      }
      for (int c = 0; c < 3; c++) *rgb++ = (uint8_t)(sum[c] / count);
    }
  }
}

ext_desktop_status image_jpeg(const ext_desktop_image *image, uint8_t **data, size_t *size, int *width, int *height) {
  /* A size that usually fits, so that a large desktop isn't encoded twice. */
  double pixels = (double)image->width * image->height, scale = 1;
  int longest = image->width > image->height ? image->width : image->height;
  while (pixels * scale * scale > 2.5e6 || longest * scale > 4096) scale *= 0.9;
  for (;; scale *= 0.8) {
    *width = (int)(image->width * scale), *height = (int)(image->height * scale);
    if (*width < 1) *width = 1;
    if (*height < 1) *height = 1;
    uint8_t *rgb = malloc((size_t)*width * (size_t)*height * 3);
    unsigned long length = 0;
    *data = NULL;
    if (!rgb) return EXT_DESKTOP_LIMIT;
    shrink(image, rgb, *width, *height);
    bool ok = encode(rgb, *width, *height, data, &length);
    free(rgb);
    if (ok && length <= MEDIA_SAMPLE_BYTES) {
      *size = length;
      return EXT_DESKTOP_OK;
    }
    free(*data);
    *data = NULL;
    if (!ok || (*width == 1 && *height == 1)) return EXT_DESKTOP_UNAVAILABLE;
  }
}
