# Camera

The `camera` host service shows a camera's live picture and hands its frames
to readers such as `decodeImage` in `ziran/qr`. Android uses Camera2. Linux
(V4L2) and the web report `unavailable` for now.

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

`open` takes `back` or `front` and asks for `android.permission.CAMERA` at run
time when needed. A live status carries two live image handles for the
newest frame. `preview` is an upright JPEG of at most 480 pixels per side for
Ziran's image view, mirrored for the front camera. `luma` is the frame's
brightness plane as `image/x-ziran-gray`: a little-endian 32-bit width and
height followed by one byte per pixel, row after row, in the sensor's
orientation. Frames come from the largest YUV size up to 1280 by 720 at no
more than about twelve per second. The service keeps the last three frames'
images, so poll and decode one frame at a time. `close` stops the camera and
releases its images. Close the camera when its view goes away.
