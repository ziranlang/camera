/* Actual V4L2 frame conversion, ring lifetime and mirroring without a device. */
#include "../linux.c"
#include <assert.h>

int main(void) {
  Camera c = {.capture.fd = -1, .width = 4, .height = 2, .stride = 12};
  const unsigned char input[24] = {16, 128, 235, 128, 81, 90,  145, 240,
                                   99, 99,  99,  99,  32, 128, 64,  128,
                                   96, 128, 128, 128, 99, 99,  99,  99};
  assert(!frame(&c, input, sizeof input - 1));
  assert(frame(&c, input, sizeof input));
  const unsigned char *bytes;
  size_t length;
  const char *mime;
  int edge;
  assert(load(&c, c.luma, &bytes, &length, &mime, &edge));
  assert(length == 16 && bytes[8] == 16 && bytes[9] == 235 && bytes[12] == 32);
  int old = c.preview;
  assert(load(&c, old, &bytes, &length, &mime, &edge));
  assert(length == 40 && bytes[8] == 0 && bytes[12] == 255);
  unsigned char first[16];
  memcpy(first, bytes + 8, 16);
  c.mirror = 1;
  assert(frame(&c, input, sizeof input));
  assert(load(&c, c.preview, &bytes, &length, &mime, &edge));
  for (unsigned x = 0; x < 4; x++) {
    assert(!memcmp(bytes + 8 + 4 * x, first + 4 * (3 - x), 4));
  }
  assert(load(&c, c.luma, &bytes, &length, &mime, &edge) && bytes[8] == 16);
  assert(frame(&c, input, sizeof input) &&
         load(&c, old, &bytes, &length, &mime, &edge));
  assert(frame(&c, input, sizeof input) &&
         !load(&c, old, &bytes, &length, &mime, &edge));
  c.next = ZX_IMAGE_SPAN - 2;
  assert(frame(&c, input, sizeof input));
  assert(c.luma > 0 && c.luma < ZX_IMAGE_SPAN && c.preview == 1);
  clear(&c);
  assert(c.preview == 0 && c.luma == 0 && c.capture.fd == -1);
  puts("PASS Linux camera frame conversion, raw geometry, mirrored preview and bounded "
       "image lifetime");
  return 0;
}
