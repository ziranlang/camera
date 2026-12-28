# Changelog

## Unreleased

- Show live Windows camera previews and supply unmirrored brightness frames to readers.

- Show an optional continuous Android camera view while scanning frames.

- Read and write service JSON with the raw `ziran/json` host codec instead of
  the runner's JavaScript `JSON`. Malformed requests fail as before; a reply
  value with no JSON form is now a named error rather than silently omitted.

- Pin ziran/host at 1431970, which builds without the runtime Lua string helper.
- Capture Linux V4L2 frames, with bounded RGBA previews and raw luma for QR/OCR.

- Report each Android frame's luma rotation alongside its upright preview, so
  OCR and original-ink geometry use the same orientation.
