# Changelog

## Unreleased

- Pin ziran/host at 1431970, which builds without the runtime Lua string helper.
- Capture Linux V4L2 frames, with bounded RGBA previews and raw luma for QR/OCR.

- Report each Android frame's luma rotation alongside its upright preview, so
  OCR and original-ink geometry use the same orientation.
