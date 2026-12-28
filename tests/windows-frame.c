/* A real Media Foundation sample, with no camera enumeration or capture. */
#include "../windows.c"
#include <assert.h>

int main(void) {
  assert(SUCCEEDED(CoInitializeEx(NULL, COINIT_MULTITHREADED)));
  assert(SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_FULL)));
  Camera c = {.width = 4, .height = 2, .stride = 12, .mirror = 1};
  const BYTE pixels[24] = {16, 128, 235, 128, 81, 90,  145, 240, 0, 0, 0, 0,
                           32, 128, 64,  128, 96, 128, 128, 128, 0, 0, 0, 0};
  IMFMediaBuffer *buffer;
  IMFSample *sample;
  BYTE *data;
  assert(SUCCEEDED(MFCreateMemoryBuffer(sizeof pixels, &buffer)));
  assert(SUCCEEDED(IMFMediaBuffer_Lock(buffer, &data, NULL, NULL)));
  memcpy(data, pixels, sizeof pixels);
  IMFMediaBuffer_Unlock(buffer);
  assert(SUCCEEDED(IMFMediaBuffer_SetCurrentLength(buffer, sizeof pixels)));
  assert(SUCCEEDED(MFCreateSample(&sample)));
  assert(SUCCEEDED(IMFSample_AddBuffer(sample, buffer)));
  Receiver *r = calloc(1, sizeof *r);
  assert(r);
  r->api.lpVtbl = &methods;
  r->refs = 1;
  c.capture.receiver = r;
  assert(receive(&r->api, S_OK, 0, 0, 0, sample) == S_OK);
  IMFSample_Release(sample);
  assert(r->ready && SUCCEEDED(consume(&c, r->sample)) && c.frame == 1);
  const BYTE *bytes;
  size_t length;
  const char *mime;
  int edge;
  assert(load(&c, c.luma, &bytes, &length, &mime, &edge));
  assert(length == 16 && bytes[8] == 16 && bytes[12] == 32);
  assert(load(&c, c.preview, &bytes, &length, &mime, &edge));
  assert(length == 40 && bytes[16] == 255 && bytes[20] == 0);
  assert(SUCCEEDED(IMFMediaBuffer_SetCurrentLength(buffer, sizeof pixels - 1)));
  assert(FAILED(consume(&c, r->sample)) && c.frame == 1);
  IMFMediaBuffer_Release(buffer);
  retain(&r->api);
  clear(&c);
  assert(!c.preview && !c.luma && !c.capture.receiver);
  assert(drop(&r->api) == 0);
  MFShutdown();
  CoUninitialize();
  puts("PASS Windows YUY2 sample, padded rows, mirrored preview, truncation and "
       "callback lifetime");
}
