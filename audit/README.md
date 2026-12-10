# Camera source review

Source baseline: `ee56470f9b329ad827dacce038757241475843b8`. The report fingerprints every source and service/package manifest. This is an internal source review, not a security certification.

The review covers the Camera2 permission fragment, generation ownership, resource acquisition and release, bounded YUV/JPEG conversion, JNI array copying and the native image-handle ring. Three lifecycle findings were fixed in the source baseline: stale permission callbacks, old failures stopping a new session, and early initialization leaking a private thread. Camera frames still occupy ordinary Java and C memory; closing releases ownership but does not guarantee erasure.

Local tests: API35 javac; API21 NDK C99 syntax checks for both ARM ABIs; formatting; full Cockpit APK linking for x86_64, armeabi-v7a and arm64-v8a. A temporary ASan+UBSan harness exercised 100,000 native image replacements with lookup/load, handle wraparound and repeated cleanup, with leak detection enabled. It does not sanitize Camera2 or the JVM.

A private API35 AVD used an emulated camera and generated test QR. The real Cockpit UI requested camera permission, showed a live image inside its existing dialog, decoded the test payload, stopped the camera, enrolled with the isolated test server using the correct token and public key, and fetched sessions. Reopening the camera also worked. Camera service inspection after pairing showed no active clients. No physical phone camera or owner screen was used.

Physical ARM camera behavior, permission-denial/recreation stress and ARM decode latency remain unverified. The module performs no cryptography; TLS enrollment belongs to Cockpit. Linux and web camera capture remain unimplemented as documented.
