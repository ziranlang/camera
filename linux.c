#define _POSIX_C_SOURCE 200809L
#include "services.h"
#include "zx/heap.h"
#include "../json/host.h"
#include <errno.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

typedef struct {
  void *data;
  size_t length;
} Buffer;

typedef struct {
  unsigned char *bytes;
  size_t length;
  int id;
  const char *mime;
} Picture;

typedef struct {
  ZxRuntime *runtime;
  int fd, base, next, preview, luma, mirror;
  unsigned width, height, stride;
  unsigned long frame;
  const char *state, *reason;
  Buffer buffers[4];
  unsigned count;
  Picture pictures[6];
  unsigned oldest;
} Camera;

static ZxValue field(ZxRuntime *r, ZxValue o, const char *k) {
  return o.type == ZX_OBJECT ? zx_get(r, o, zx_utf8(r, k)) : zx_void();
}

static int eq(ZxValue v, const char *s) {
  if (v.type != ZX_STRING || v.heap->length != strlen(s)) {
    return 0;
  }
  for (size_t i = 0; i < v.heap->length; i++) {
    if (v.heap->text[i] != (unsigned char)s[i]) {
      return 0;
    }
  }
  return 1;
}

static int control(int fd, unsigned long op, void *data) {
  int result;
  do {
    result = ioctl(fd, op, data);
  } while (result < 0 && errno == EINTR);
  return result;
}

static void clear(Camera *c) {
  if (c->fd >= 0) {
    enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    control(c->fd, VIDIOC_STREAMOFF, &type);
  }
  for (unsigned i = 0; i < c->count; i++) {
    if (c->buffers[i].data && c->buffers[i].data != MAP_FAILED) {
      munmap(c->buffers[i].data, c->buffers[i].length);
    }
  }
  c->count = 0;
  if (c->fd >= 0) {
    close(c->fd);
  }
  c->fd = -1;
  for (unsigned i = 0; i < 6; i++) {
    free(c->pictures[i].bytes);
    c->pictures[i] = (Picture){0};
  }
  c->preview = c->luma = 0;
  c->width = c->height = 0;
  c->frame = 0;
  c->state = "closed";
  c->reason = "";
}

static int load(void *host, int id, const unsigned char **bytes, size_t *length,
                const char **mime, int *edge) {
  Camera *c = host;
  for (unsigned i = 0; i < 6; i++) {
    if (c->pictures[i].id == id && id) {
      *bytes = c->pictures[i].bytes;
      *length = c->pictures[i].length;
      *mime = c->pictures[i].mime;
      *edge = 0;
      return 1;
    }
  }
  return 0;
}

static void loaded(void *h, int id, int decoded) {
  (void)h;
  (void)id;
  (void)decoded;
}

static void little(unsigned char *p, unsigned n) {
  for (unsigned i = 0; i < 4; i++) {
    p[i] = (unsigned char)(n >> (8 * i));
  }
}

static int keep(Camera *c, unsigned char *bytes, size_t length, const char *mime) {
  Picture *p = &c->pictures[c->oldest++ % 6];
  free(p->bytes);
  c->next = (c->next % (ZX_IMAGE_SPAN - 1)) + 1;
  int id = c->base + c->next;
  *p = (Picture){bytes, length, id, mime};
  return id;
}

static unsigned char clamp(int n) {
  return n < 0 ? 0 : n > 255 ? 255 : (unsigned char)n;
}

static int frame(Camera *c, const unsigned char *data, size_t length) {
  if (length < (size_t)c->stride * c->height) {
    return 0;
  }
  size_t size = (size_t)c->width * c->height;
  unsigned char *gray = malloc(size + 8);
  if (!gray) {
    return 0;
  }
  little(gray, c->width);
  little(gray + 4, c->height);
  for (unsigned y = 0; y < c->height; y++) {
    for (unsigned x = 0; x < c->width; x++) {
      gray[8 + (size_t)y * c->width + x] = data[(size_t)y * c->stride + 2 * x];
    }
  }
  unsigned step = (c->width > c->height ? c->width : c->height) + 479;
  step /= 480;
  unsigned pw = c->width / step, ph = c->height / step;
  size_t previewSize = 8 + (size_t)pw * ph * 4;
  unsigned char *rgba = malloc(previewSize);
  if (!rgba) {
    free(gray);
    return 0;
  }
  little(rgba, pw);
  little(rgba + 4, ph);
  for (unsigned y = 0; y < ph; y++) {
    for (unsigned x = 0; x < pw; x++) {
      unsigned sx = (c->mirror ? pw - 1 - x : x) * step, sy = y * step;
      size_t at = (size_t)sy * c->stride + (sx & ~1u) * 2;
      int yy = data[at + ((sx & 1) ? 2 : 0)] - 16, u = data[at + 1] - 128,
          v = data[at + 3] - 128;
      unsigned char *p = rgba + 8 + ((size_t)y * pw + x) * 4;
      p[0] = clamp((298 * yy + 409 * v + 128) >> 8);
      p[1] = clamp((298 * yy - 100 * u - 208 * v + 128) >> 8);
      p[2] = clamp((298 * yy + 516 * u + 128) >> 8);
      p[3] = 255;
    }
  }
  c->luma = keep(c, gray, size + 8, "image/x-ziran-gray");
  c->preview = keep(c, rgba, previewSize, "image/x-ziran-rgba");
  c->frame++;
  return 1;
}

static void open_camera(Camera *c, int mirror) {
  clear(c);
  c->mirror = mirror;
  for (int i = 0; i < 64; i++) {
    char path[32];
    snprintf(path, sizeof path, "/dev/video%d", i);
    int fd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
      continue;
    }
    struct v4l2_capability cap = {0};
    if (control(fd, VIDIOC_QUERYCAP, &cap) < 0) {
      close(fd);
      continue;
    }
    unsigned flags =
        cap.capabilities & V4L2_CAP_DEVICE_CAPS ? cap.device_caps : cap.capabilities;
    if ((flags & (V4L2_CAP_VIDEO_CAPTURE | V4L2_CAP_STREAMING)) !=
        (V4L2_CAP_VIDEO_CAPTURE | V4L2_CAP_STREAMING)) {
      close(fd);
      continue;
    }
    c->fd = fd;
    break;
  }
  if (c->fd < 0) {
    c->state = "unavailable";
    c->reason = "camera";
    return;
  }
  struct v4l2_format format = {.type = V4L2_BUF_TYPE_VIDEO_CAPTURE};
  format.fmt.pix.width = 1280;
  format.fmt.pix.height = 720;
  format.fmt.pix.pixelformat = V4L2_PIX_FMT_YUYV;
  format.fmt.pix.field = V4L2_FIELD_ANY;
  if (control(c->fd, VIDIOC_S_FMT, &format) < 0 ||
      format.fmt.pix.pixelformat != V4L2_PIX_FMT_YUYV || format.fmt.pix.width < 2 ||
      format.fmt.pix.width % 2 || format.fmt.pix.width > 4096 ||
      format.fmt.pix.height < 1 || format.fmt.pix.height > 4096) {
    goto error;
  }
  c->width = format.fmt.pix.width;
  c->height = format.fmt.pix.height;
  c->stride = format.fmt.pix.bytesperline;
  if (c->stride < c->width * 2 || c->stride > 32768) {
    goto error;
  }
  struct v4l2_requestbuffers request = {
      .count = 4, .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP};
  if (control(c->fd, VIDIOC_REQBUFS, &request) < 0 || request.count < 2 ||
      request.count > 4) {
    goto error;
  }
  for (unsigned i = 0; i < request.count; i++) {
    struct v4l2_buffer b = {
        .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP, .index = i};
    if (control(c->fd, VIDIOC_QUERYBUF, &b) < 0 ||
        b.length < (size_t)c->stride * c->height) {
      goto error;
    }
    void *data =
        mmap(NULL, b.length, PROT_READ | PROT_WRITE, MAP_SHARED, c->fd, b.m.offset);
    if (data == MAP_FAILED) {
      goto error;
    }
    c->buffers[c->count++] = (Buffer){data, b.length};
    if (control(c->fd, VIDIOC_QBUF, &b) < 0) {
      goto error;
    }
  }
  enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
  if (control(c->fd, VIDIOC_STREAMON, &type) < 0) {
    goto error;
  }
  c->state = "starting";
  return;
error:
  clear(c);
  c->state = "error";
  c->reason = "camera";
}

static void poll_camera(Camera *c) {
  if (c->fd < 0) {
    return;
  }
  struct v4l2_buffer b = {.type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
                          .memory = V4L2_MEMORY_MMAP};
  if (control(c->fd, VIDIOC_DQBUF, &b) < 0) {
    if (errno != EAGAIN) {
      clear(c);
      c->state = "error";
      c->reason = "stopped";
    }
    return;
  }
  int okay = b.index < c->count && b.bytesused <= c->buffers[b.index].length &&
             frame(c, c->buffers[b.index].data, b.bytesused);
  int queued = control(c->fd, VIDIOC_QBUF, &b);
  if (!okay || queued < 0) {
    clear(c);
    c->state = "error";
    c->reason = "camera";
  } else {
    c->state = "live";
  }
}

/* Replies are raw JSON data. A value with no RFC 8259 form is a defect in
 * this provider: fail with its name instead of dropping it. */
static ZxValue camera_wire(ZxRuntime *r, ZxValue data) {
  ZiranJsonHostResult written = ziran_json_host_write(r, data);
  if (written.error) {
    zx_error("camera JSON data: %s", written.error);
  }
  return written.value;
}

static ZxValue status(ZxRuntime *r, Camera *c) {
  ZxValue keys[] = {zx_utf8(r, "state"),   zx_utf8(r, "reason"), zx_utf8(r, "frame"),
                    zx_utf8(r, "width"),   zx_utf8(r, "height"), zx_utf8(r, "rotation"),
                    zx_utf8(r, "preview"), zx_utf8(r, "luma")};
  unsigned step = ((c->width > c->height ? c->width : c->height) + 479) / 480;
  if (!step) {
    step = 1;
  }
  ZxValue values[] = {
      zx_utf8(r, c->state),        zx_utf8(r, c->reason ? c->reason : ""),
      zx_number(c->frame),         zx_number(c->width / step),
      zx_number(c->height / step), zx_number(0),
      zx_number(c->preview),       zx_number(c->luma)};
  return camera_wire(r, zx_object(r, keys, values, 8));
}

static ZxValue call(ZxRuntime *r, void *host, ZxValue request) {
  Camera *c = host;
  ZxValue input = request.type == ZX_STRING && request.heap->length <= 256
                      ? ziran_json_host_read(r, request).value
                      : zx_void();
  ZxValue op = field(r, input, "op");
  if (eq(op, "open")) {
    ZxValue facing = field(r, input, "facing");
    if (!eq(facing, "back") && !eq(facing, "front")) {
      goto bad;
    }
    open_camera(c, eq(facing, "front"));
  } else if (eq(op, "poll")) {
    poll_camera(c);
  } else if (eq(op, "close")) {
    clear(c);
  } else if (!eq(op, "settings")) {
    goto bad;
  }
  return status(r, c);
bad:;
  Camera invalid = {.state = "error", .reason = "request"};
  return status(r, &invalid);
}

static void dispose(void *host) {
  Camera *c = host;
  clear(c);
  zx_image_provider_close(c->runtime, c);
  free(c);
}

void zx_camera_prepare(ZxRuntime *r, void *platform) {
  (void)platform;
  Camera *c = calloc(1, sizeof *c);
  if (!c) {
    zx_error("cannot allocate camera service");
  }
  c->runtime = r;
  c->fd = -1;
  c->state = "closed";
  c->base = zx_image_provider(r, load, loaded, c);
  zx_register_service(r, "camera", call, c, dispose);
}
