#define COBJMACROS
#include "services.h"
#include "zx/heap.h"
#include "../json/host.h"
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <stdlib.h>
#include <string.h>

/* One outstanding request. The reader can retain its callback past close,
 * so it never holds a pointer into the runtime or camera. */
typedef struct {
  IMFSourceReaderCallback api;
  LONG refs;
  SRWLOCK lock;
  int ready;
  HRESULT result;
  IMFSample *sample;
} Receiver;

typedef struct {
  int com, mf;
  IMFMediaSource *source;
  IMFSourceReader *reader;
  Receiver *receiver;
} Capture;

#include "desktop.h"

static ULONG WINAPI retain(IMFSourceReaderCallback *api) {
  return InterlockedIncrement(&((Receiver *)api)->refs);
}

static ULONG WINAPI drop(IMFSourceReaderCallback *api) {
  Receiver *r = (Receiver *)api;
  ULONG refs = InterlockedDecrement(&r->refs);
  if (!refs) {
    if (r->sample) {
      IMFSample_Release(r->sample);
    }
    free(r);
  }
  return refs;
}

static HRESULT WINAPI query(IMFSourceReaderCallback *api, REFIID id, void **out) {
  if (!out) {
    return E_POINTER;
  }
  *out = NULL;
  if (!IsEqualIID(id, &IID_IUnknown) && !IsEqualIID(id, &IID_IMFSourceReaderCallback)) {
    return E_NOINTERFACE;
  }
  retain(api);
  *out = api;
  return S_OK;
}

static HRESULT WINAPI receive(IMFSourceReaderCallback *api, HRESULT hr, DWORD stream,
                              DWORD flags, LONGLONG time, IMFSample *sample) {
  (void)stream;
  (void)time;
  Receiver *r = (Receiver *)api;
  if (flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_ENDOFSTREAM |
               MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED)) {
    hr = E_FAIL;
  }
  AcquireSRWLockExclusive(&r->lock);
  if (sample) {
    IMFSample_AddRef(sample);
  }
  r->sample = sample;
  r->result = hr;
  r->ready = 1;
  ReleaseSRWLockExclusive(&r->lock);
  return S_OK;
}

static HRESULT WINAPI flushed(IMFSourceReaderCallback *api, DWORD stream) {
  (void)api;
  (void)stream;
  return S_OK;
}

static HRESULT WINAPI event_received(IMFSourceReaderCallback *api, DWORD stream,
                                     IMFMediaEvent *event) {
  (void)api;
  (void)stream;
  (void)event;
  return S_OK;
}

static IMFSourceReaderCallbackVtbl methods = {query,   retain,  drop,
                                              receive, flushed, event_received};

static void clear(Camera *c) {
  Capture *p = &c->capture;
  if (p->source) {
    IMFMediaSource_Shutdown(p->source);
  }
  if (p->reader) {
    IMFSourceReader_Release(p->reader);
  }
  if (p->source) {
    IMFMediaSource_Release(p->source);
  }
  if (p->receiver) {
    drop(&p->receiver->api);
  }
  if (p->mf) {
    MFShutdown();
  }
  if (p->com) {
    CoUninitialize();
  }
  *p = (Capture){0};
  clear_images(c);
}

#define VIDEO_STREAM ((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM)

static HRESULT next_frame(Capture *p) {
  return IMFSourceReader_ReadSample(p->reader, VIDEO_STREAM, 0, NULL, NULL, NULL, NULL);
}

static HRESULT configure(Camera *c) {
  IMFSourceReader *reader = c->capture.reader;
  IMFMediaType *type = NULL;
  HRESULT hr = MFCreateMediaType(&type);
  if (SUCCEEDED(hr)) {
    hr = IMFMediaType_SetGUID(type, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
  }
  if (SUCCEEDED(hr)) {
    hr = IMFMediaType_SetGUID(type, &MF_MT_SUBTYPE, &MFVideoFormat_YUY2);
  }
  if (SUCCEEDED(hr)) {
    hr = IMFSourceReader_SetCurrentMediaType(reader, VIDEO_STREAM, NULL, type);
  }
  if (type) {
    IMFMediaType_Release(type);
  }
  if (FAILED(hr)) {
    return hr;
  }
  hr = IMFSourceReader_GetCurrentMediaType(reader, VIDEO_STREAM, &type);
  if (FAILED(hr)) {
    return hr;
  }
  UINT64 size = 0;
  hr = IMFMediaType_GetUINT64(type, &MF_MT_FRAME_SIZE, &size);
  c->width = size >> 32;
  c->height = (UINT32)size;
  if (FAILED(IMFMediaType_GetUINT32(type, &MF_MT_DEFAULT_STRIDE, &c->stride))) {
    c->stride = c->width * 2;
  }
  IMFMediaType_Release(type);
  if (FAILED(hr) || !c->width || (c->width & 1) || c->width > 4096 || !c->height ||
      c->height > 4096 || c->stride < c->width * 2 || c->stride > 32768) {
    return E_FAIL;
  }
  return next_frame(&c->capture);
}

static void open_camera(Camera *c, int mirror) {
  clear(c);
  c->mirror = mirror;
  Capture *p = &c->capture;
  IMFAttributes *attrs = NULL;
  IMFActivate **devices = NULL;
  UINT32 count = 0;
  HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
  p->com = SUCCEEDED(hr);
  if (p->com || hr == RPC_E_CHANGED_MODE) {
    hr = MFStartup(MF_VERSION, MFSTARTUP_FULL);
  }
  p->mf = SUCCEEDED(hr);
  if (SUCCEEDED(hr)) {
    hr = MFCreateAttributes(&attrs, 2);
  }
  if (SUCCEEDED(hr)) {
    hr = IMFAttributes_SetGUID(attrs, &MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE,
                               &MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
  }
  if (SUCCEEDED(hr)) {
    hr = MFEnumDeviceSources(attrs, &devices, &count);
  }
  int missing = SUCCEEDED(hr) && !count;
  if (missing) {
    hr = E_FAIL;
  }
  if (SUCCEEDED(hr)) {
    hr = IMFActivate_ActivateObject(devices[0], &IID_IMFMediaSource,
                                    (void **)&p->source);
  }
  for (UINT32 i = 0; i < count; i++) {
    IMFActivate_Release(devices[i]);
  }
  CoTaskMemFree(devices);
  if (SUCCEEDED(hr)) {
    p->receiver = calloc(1, sizeof *p->receiver);
    if (!p->receiver) {
      hr = E_OUTOFMEMORY;
    } else {
      p->receiver->api.lpVtbl = &methods;
      p->receiver->refs = 1;
      hr = IMFAttributes_SetUnknown(attrs, &MF_SOURCE_READER_ASYNC_CALLBACK,
                                    (IUnknown *)p->receiver);
    }
  }
  if (SUCCEEDED(hr)) {
    hr = MFCreateSourceReaderFromMediaSource(p->source, attrs, &p->reader);
  }
  if (attrs) {
    IMFAttributes_Release(attrs);
  }
  if (SUCCEEDED(hr)) {
    hr = configure(c);
  }
  if (SUCCEEDED(hr)) {
    c->state = "starting";
    return;
  }
  clear(c);
  c->state = missing ? "unavailable" : hr == E_ACCESSDENIED ? "denied" : "error";
  c->reason = hr == E_ACCESSDENIED ? "blocked" : "camera";
}

static HRESULT consume(Camera *c, IMFSample *sample) {
  IMFMediaBuffer *buffer = NULL;
  HRESULT hr = IMFSample_ConvertToContiguousBuffer(sample, &buffer);
  if (FAILED(hr)) {
    return hr;
  }
  BYTE *bytes;
  DWORD size;
  hr = IMFMediaBuffer_Lock(buffer, &bytes, NULL, &size);
  if (SUCCEEDED(hr)) {
    if (!frame(c, bytes, size)) {
      hr = E_FAIL;
    }
    IMFMediaBuffer_Unlock(buffer);
  }
  IMFMediaBuffer_Release(buffer);
  return hr;
}

static void poll_camera(Camera *c) {
  Receiver *r = c->capture.receiver;
  if (!r) {
    return;
  }
  AcquireSRWLockExclusive(&r->lock);
  int ready = r->ready;
  HRESULT hr = r->result;
  IMFSample *sample = r->sample;
  r->sample = NULL;
  r->ready = 0;
  ReleaseSRWLockExclusive(&r->lock);
  if (!ready) {
    return;
  }
  if (sample) {
    if (SUCCEEDED(hr)) {
      hr = consume(c, sample);
    }
    IMFSample_Release(sample);
    if (SUCCEEDED(hr)) {
      c->state = "live";
    }
  }
  if (FAILED(hr) || FAILED(next_frame(&c->capture))) {
    clear(c);
    c->state = "error";
    c->reason = "stopped";
  }
}
