#include "services.h"

static ZxValue unavailable(ZxRuntime *runtime, void *host, ZxValue request) {
  (void)host;
  (void)request;
  return zx_utf8(runtime, "{\"state\":\"unavailable\"}");
}

void zx_camera_prepare(ZxRuntime *runtime, void *platform) {
  (void)platform;
  zx_register_service(runtime, "camera", unavailable, NULL, NULL);
}
