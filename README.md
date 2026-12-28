# Camera

The `camera` host service shows a camera's live picture and hands its frames
to readers such as `decodeImage` in `ziran/qr`. Android uses Camera2. Linux uses V4L2 streaming capture with YUYV frames.
The web reports `unavailable`.

`ziran/camera/camera` exposes `open(facing)`, `poll()`, `close()` and
`openSettings()`. Each returns a status with `state`, `reason`, `frame`,
`width`, `height`, `rotation`, `preview` and `luma`. `rotation` is the clockwise
quarter-turn (0, 90, 180 or 270 degrees) from that frame's raw luma to its upright
preview. It is captured with the frame, so readers can rotate recognition and
geometry consistently even if the display turns while processing.

| State | Meaning |
| --- | --- |
| `permission` | Android is asking for the camera permission. |
| `starting` | The camera is opening. |
| `live` | Frames arrive. `frame` increases with each new one. |
| `denied` | The permission was refused. `reason` is `blocked` when Android no longer asks, so the app's settings must allow it (`openSettings`). |
| `unavailable` | No camera faces the requested way, or the platform has no camera service. |
| `error` | The camera stopped: `stopped` (another app or the system took it), `busy`, `disabled` or `camera`. |
| `closed` | Not started, or closed. |

On Android, `open("back", true)` displays a centered live Camera2 surface until close. This mode returns luma for analysis and skips JPEG previews. Other platforms keep the usual preview handles.

`open` takes `back` or `front` and asks for `android.permission.CAMERA` at run
time when needed. A live status carries two live image handles for the
newest frame. `preview` is an upright image of at most 480 pixels per side for
Ziran's image view, mirrored for the front camera. `luma` is the frame's
brightness plane as `image/x-ziran-gray`: a little-endian 32-bit width and
height followed by one byte per pixel, row after row, in the sensor's
orientation. Frames come from the largest YUV size up to 1280 by 720 at no
more than about twelve per second. The service keeps the last three frames'
images, so poll and decode one frame at a time. `close` stops the camera and
releases its images. Close the camera when its view goes away.

Linux provides its preview as `image/x-ziran-rgba` (8-byte little-endian
width/height header, followed by RGBA pixels). The raw luma stays unmirrored
and reports rotation zero. It opens the first V4L2 capture device supporting
streaming YUYV at up to 4096 pixels per edge; unsupported formats report an
error. Linux external cameras do not expose Android facing selection or
permission settings. No actual Linux camera device was exercised by the
frame-conversion regression.

The fixture `tests/linux-frame.c` exercises production conversion, stride,
front preview mirroring, unmirrored raw geometry, handle wrap, image lifetime
and cleanup under ASan/UBSan, without accessing a camera.

Windows uses the first Media Foundation video capture device. It requests
YUY2 and reads one sample asynchronously per poll. The system provides
capture and format negotiation through the Windows SDK interfaces exposed
by MinGW-w64. No camera driver or codec is bundled. The BSD-3-Clause Linux
YUYV conversion, three-frame image ring and service contract are shared in
`desktop.h`. The same geometry and front preview mirroring apply on both
desktops. Windows reports an error for an unsupported format or a frame
larger than 4096 pixels on either side.

Run `sh ../../tools/native-env ../../tools/private-app sh tests/windows-frame.sh`
for the synthetic Media Foundation sample test under Wine. It does not open
a camera. Real device selection and camera permission prompts require a
separate hardware check.
