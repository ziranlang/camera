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
  int fd;
  Buffer buffers[4];
  unsigned count;
} Capture;

#include "desktop.h"

static int control(int fd, unsigned long op, void *data) {
  int result;
  do {
    result = ioctl(fd, op, data);
  } while (result < 0 && errno == EINTR);
  return result;
}

static void clear(Camera *c) {
  if (c->capture.fd >= 0) {
    enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    control(c->capture.fd, VIDIOC_STREAMOFF, &type);
  }
  for (unsigned i = 0; i < c->capture.count; i++) {
    if (c->capture.buffers[i].data && c->capture.buffers[i].data != MAP_FAILED) {
      munmap(c->capture.buffers[i].data, c->capture.buffers[i].length);
    }
  }
  c->capture.count = 0;
  if (c->capture.fd >= 0) {
    close(c->capture.fd);
  }
  c->capture.fd = -1;
  clear_images(c);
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
    c->capture.fd = fd;
    break;
  }
  if (c->capture.fd < 0) {
    c->state = "unavailable";
    c->reason = "camera";
    return;
  }
  struct v4l2_format format = {.type = V4L2_BUF_TYPE_VIDEO_CAPTURE};
  format.fmt.pix.width = 1280;
  format.fmt.pix.height = 720;
  format.fmt.pix.pixelformat = V4L2_PIX_FMT_YUYV;
  format.fmt.pix.field = V4L2_FIELD_ANY;
  if (control(c->capture.fd, VIDIOC_S_FMT, &format) < 0 ||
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
  if (control(c->capture.fd, VIDIOC_REQBUFS, &request) < 0 || request.count < 2 ||
      request.count > 4) {
    goto error;
  }
  for (unsigned i = 0; i < request.count; i++) {
    struct v4l2_buffer b = {
        .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP, .index = i};
    if (control(c->capture.fd, VIDIOC_QUERYBUF, &b) < 0 ||
        b.length < (size_t)c->stride * c->height) {
      goto error;
    }
    void *data =
        mmap(NULL, b.length, PROT_READ | PROT_WRITE, MAP_SHARED, c->capture.fd, b.m.offset);
    if (data == MAP_FAILED) {
      goto error;
    }
    c->capture.buffers[c->capture.count++] = (Buffer){data, b.length};
    if (control(c->capture.fd, VIDIOC_QBUF, &b) < 0) {
      goto error;
    }
  }
  enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
  if (control(c->capture.fd, VIDIOC_STREAMON, &type) < 0) {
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
  if (c->capture.fd < 0) {
    return;
  }
  struct v4l2_buffer b = {.type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
                          .memory = V4L2_MEMORY_MMAP};
  if (control(c->capture.fd, VIDIOC_DQBUF, &b) < 0) {
    if (errno != EAGAIN) {
      clear(c);
      c->state = "error";
      c->reason = "stopped";
    }
    return;
  }
  int okay = b.index < c->capture.count && b.bytesused <= c->capture.buffers[b.index].length &&
             frame(c, c->capture.buffers[b.index].data, b.bytesused);
  int queued = control(c->capture.fd, VIDIOC_QBUF, &b);
  if (!okay || queued < 0) {
    clear(c);
    c->state = "error";
    c->reason = "camera";
  } else {
    c->state = "live";
  }
}
