#include "android.h"
#include "zx/heap.h"
#include "../json/host.h"

#include <stdlib.h>
#include <string.h>

#define PICTURE_SLOTS 6
#define PREVIEW_BYTES (4u * 1024u * 1024u)
#define LUMA_BYTES (8u + 4096u * 4096u)

typedef struct {
  int id;
  unsigned char *bytes;
  size_t length;
  const char *mime;
} Picture;

typedef struct {
  ZxRuntime *runtime;
  ZxJavaService *java;
  jmethodID take_luma, take_preview;
  int base, next;
  double frame;
  int preview, luma;
  size_t oldest;
  Picture pictures[PICTURE_SLOTS];
} Camera;

static ZxValue field(ZxRuntime *runtime, ZxValue object, const char *key) {
  return object.type == ZX_OBJECT ? zx_get(runtime, object, zx_utf8(runtime, key))
                                  : zx_void();
}

static int equals(ZxValue value, const char *expected) {
  if (value.type != ZX_STRING || value.heap->length != strlen(expected)) {
    return 0;
  }
  for (size_t i = 0; i < value.heap->length; i++) {
    if (value.heap->text[i] != (unsigned char)expected[i]) {
      return 0;
    }
  }
  return 1;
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

static ZxValue failure(ZxRuntime *runtime, const char *reason) {
  ZxValue keys[] = {zx_utf8(runtime, "state"), zx_utf8(runtime, "reason")};
  ZxValue values[] = {zx_utf8(runtime, "error"), zx_utf8(runtime, reason)};
  return camera_wire(runtime, zx_object(runtime, keys, values, 2));
}

static void forget(Picture *picture) {
  free(picture->bytes);
  *picture = (Picture){0};
}

static void forget_all(Camera *camera) {
  for (size_t i = 0; i < PICTURE_SLOTS; i++) {
    forget(&camera->pictures[i]);
  }
  camera->frame = 0;
  camera->preview = 0;
  camera->luma = 0;
}

static Picture *find(Camera *camera, int id) {
  for (size_t i = 0; i < PICTURE_SLOTS; i++) {
    if (id && camera->pictures[i].id == id) {
      return &camera->pictures[i];
    }
  }
  return NULL;
}

static int load(void *opaque, int id, const unsigned char **bytes, size_t *length,
                const char **mime, int *edge) {
  Picture *picture = find(opaque, id);
  if (!picture) {
    return 0;
  }
  *bytes = picture->bytes;
  *length = picture->length;
  *mime = picture->mime;
  *edge = 0;
  return 1;
}

static void loaded(void *opaque, int id, int decoded) {
  (void)opaque;
  (void)id;
  (void)decoded;
}

static unsigned char *take(Camera *camera, jmethodID method, size_t limit,
                           size_t *length) {
  ZxJavaService *java = camera->java;
  JNIEnv *env = NULL;
  if ((*java->vm)->GetEnv(java->vm, (void **)&env, JNI_VERSION_1_6) != JNI_OK) {
    return NULL;
  }
  jbyteArray array = (*env)->CallObjectMethod(env, java->object, method);
  if ((*env)->ExceptionCheck(env)) {
    (*env)->ExceptionClear(env);
    return NULL;
  }
  if (!array) {
    return NULL;
  }
  jsize size = (*env)->GetArrayLength(env, array);
  unsigned char *bytes =
      size > 0 && (size_t)size <= limit ? malloc((size_t)size) : NULL;
  if (bytes) {
    (*env)->GetByteArrayRegion(env, array, 0, size, (jbyte *)bytes);
  }
  (*env)->DeleteLocalRef(env, array);
  if ((*env)->ExceptionCheck(env)) {
    (*env)->ExceptionClear(env);
    free(bytes);
    return NULL;
  }
  *length = (size_t)size;
  return bytes;
}

static int keep(Camera *camera, unsigned char *bytes, size_t length, const char *mime) {
  Picture *picture = &camera->pictures[camera->oldest];
  camera->oldest = (camera->oldest + 1) % PICTURE_SLOTS;
  forget(picture);
  if (camera->next >= ZX_IMAGE_SPAN - 1) {
    camera->next = 0;
  }
  picture->id = camera->base + ++camera->next;
  picture->bytes = bytes;
  picture->length = length;
  picture->mime = mime;
  return picture->id;
}

static const char *take_frame(Camera *camera, double frame, int surface) {
  size_t luma_length = 0, preview_length = 0;
  unsigned char *luma = take(camera, camera->take_luma, LUMA_BYTES, &luma_length);
  unsigned char *preview =
      luma && !surface ? take(camera, camera->take_preview, PREVIEW_BYTES, &preview_length) : NULL;
  if (!luma || (!surface && !preview)) {
    free(luma);
    free(preview);
    return "camera";
  }
  camera->luma = keep(camera, luma, luma_length, "image/x-ziran-gray");
  camera->preview = surface ? 0 : keep(camera, preview, preview_length, "image/jpeg");
  camera->frame = frame;
  return NULL;
}

static ZxValue live(ZxRuntime *runtime, Camera *camera, ZxValue status) {
  ZxValue frame = field(runtime, status, "frame");
  if (frame.type != ZX_NUMBER) {
    return camera_wire(runtime, status);
  }
  if (frame.number != camera->frame) {
    const char *problem = take_frame(camera, frame.number, equals(field(runtime, status, "view"), "surface"));
    if (problem) {
      return failure(runtime, problem);
    }
  }
  zx_set(runtime, status, zx_utf8(runtime, "preview"), zx_number(camera->preview));
  zx_set(runtime, status, zx_utf8(runtime, "luma"), zx_number(camera->luma));
  return camera_wire(runtime, status);
}

static ZxValue call(ZxRuntime *runtime, void *opaque, ZxValue input) {
  Camera *camera = opaque;
  if (input.type != ZX_STRING || input.heap->length > 256) {
    return failure(runtime, "request");
  }
  ZxValue operation = ziran_json_host_read(runtime, input).value;
  operation = field(runtime, operation, "op");
  ZxValue reply = zx_java_call(runtime, camera->java, input);
  if (reply.type != ZX_STRING) {
    return failure(runtime, "unavailable");
  }
  ZxValue status = ziran_json_host_read(runtime, reply).value;
  if (!equals(field(runtime, status, "state"), "live")) {
    forget_all(camera);
    return reply;
  }
  return equals(operation, "poll") ? live(runtime, camera, status) : reply;
}

static void dispose(void *opaque) {
  Camera *camera = opaque;
  forget_all(camera);
  zx_image_provider_close(camera->runtime, camera);
  zx_java_dispose(camera->java);
  free(camera);
}

void zx_camera_prepare(ZxRuntime *runtime, void *platform) {
  Camera *camera = calloc(1, sizeof *camera);
  if (!camera) {
    zx_error("cannot allocate camera service");
  }
  camera->runtime = runtime;
  camera->java = zx_java_window_service(platform, "com/ziran/modules/Camera");
  JNIEnv *env = ((ZxAndroidContext *)platform)->env;
  jclass type = (*env)->GetObjectClass(env, camera->java->object);
  camera->take_luma = (*env)->GetMethodID(env, type, "takeLuma", "()[B");
  camera->take_preview = (*env)->GetMethodID(env, type, "takePreview", "()[B");
  (*env)->DeleteLocalRef(env, type);
  if (!camera->take_luma || !camera->take_preview) {
    zx_error("invalid Android camera service");
  }
  camera->base = zx_image_provider(runtime, load, loaded, camera);
  zx_register_service(runtime, "camera", call, camera, dispose);
}
