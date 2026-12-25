package com.ziran.modules;

import android.Manifest;
import android.app.Activity;
import android.app.Fragment;
import android.app.FragmentManager;
import android.content.ActivityNotFoundException;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.graphics.Bitmap;
import android.graphics.ImageFormat;
import android.hardware.camera2.CameraAccessException;
import android.hardware.camera2.CameraCaptureSession;
import android.hardware.camera2.CameraCharacteristics;
import android.hardware.camera2.CameraDevice;
import android.hardware.camera2.CameraManager;
import android.hardware.camera2.CaptureRequest;
import android.hardware.camera2.params.StreamConfigurationMap;
import android.media.Image;
import android.media.ImageReader;
import android.net.Uri;
import android.os.Build;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.SystemClock;
import android.provider.Settings;
import android.util.Size;
import android.view.Surface;
import android.view.SurfaceView;
import android.view.SurfaceHolder;
import android.view.Gravity;
import android.view.ViewGroup;
import android.widget.FrameLayout;
import java.util.Arrays;
import java.io.ByteArrayOutputStream;
import java.nio.ByteBuffer;
import java.util.Collections;
import java.util.concurrent.atomic.AtomicReference;
import org.json.JSONException;
import org.json.JSONObject;

public final class Camera {
    private static final int FRAME_WIDTH = 1280;
    private static final int FRAME_HEIGHT = 720;
    private static final int PREVIEW_EDGE = 480;
    private static final int PREVIEW_QUALITY = 75;
    private static final long FRAME_INTERVAL = 80;
    private static final String PERMISSION_TAG = "com.ziran.modules.Camera.permission";

    private final Context context;
    private final AtomicReference<Activity> window;
    private final CameraManager manager;
    private final Object lock = new Object();

    private String state = "closed";
    private String reason = "";
    private int generation;
    private int sequence;
    private byte[] luma;
    private byte[] preview;
    private int previewWidth;
    private int previewHeight;
    private int frameRotation;
    private byte[] polledLuma;
    private byte[] polledPreview;

    private HandlerThread thread;
    private Handler handler;
    private ImageReader reader;
    private CameraDevice device;
    private CameraCaptureSession session;
    private int sensorOrientation;
    private boolean front;
    private long lastFrame;
    private boolean liveView;
    private SurfaceView view;
    private Surface display;
    private boolean configuring;

    public static final class Permission extends Fragment {
        Camera camera;
        String cameraId;
        int generation;

        @Override
        public void onRequestPermissionsResult(
            int request, String[] names, int[] results) {
            Camera owner = camera;
            camera = null;
            Activity activity = getActivity();
            boolean granted =
                results.length > 0 && results[0] == PackageManager.PERMISSION_GRANTED;
            FragmentManager fragments = getFragmentManager();
            if (fragments != null)
                fragments.beginTransaction().remove(this).commitAllowingStateLoss();
            if (owner != null)
                owner.answered(generation, cameraId, granted, activity);
        }
    }

    public Camera(Context context, AtomicReference<Activity> window) {
        this.context = context;
        this.window = window;
        this.manager = (CameraManager) context.getSystemService(Context.CAMERA_SERVICE);
    }

    public String call(String request) {
        try {
            JSONObject input = new JSONObject(request);
            switch (input.optString("op")) {
                case "open":
                    return open(input.optString("facing", "back"), input.optBoolean("liveView"));
                case "poll":
                    return poll();
                case "close":
                    stop("closed", "");
                    return status(false);
                case "settings":
                    return settings();
                default:
                    return failure("request");
            }
        } catch (JSONException error) {
            return failure("request");
        }
    }

    public void close() {
        stop("closed", "");
    }

    public byte[] takeLuma() {
        synchronized (lock) {
            return polledLuma;
        }
    }

    public byte[] takePreview() {
        synchronized (lock) {
            return polledPreview;
        }
    }

    private String open(String facing, boolean live) {
        if (!"back".equals(facing) && !"front".equals(facing))
            return failure("request");
        synchronized (lock) {
            if ("permission".equals(state) || "starting".equals(state)
                || "live".equals(state))
                return statusLocked(false);
            liveView = live;
        }
        Activity activity = window.get();
        if (activity == null || activity.isFinishing())
            return failure("unavailable");
        String id = cameraFacing("front".equals(facing));
        if (id == null) {
            set("unavailable", "");
            return status(false);
        }
        if (Build.VERSION.SDK_INT >= 23
            && context.checkSelfPermission(Manifest.permission.CAMERA)
                != PackageManager.PERMISSION_GRANTED) {
            int token = set("permission", "");
            activity.runOnUiThread(() -> ask(activity, token, id));
            return status(false);
        }
        start(set("starting", ""), id);
        return status(false);
    }

    private String cameraFacing(boolean wantFront) {
        if (manager == null)
            return null;
        try {
            int wanted = wantFront ? CameraCharacteristics.LENS_FACING_FRONT
                                   : CameraCharacteristics.LENS_FACING_BACK;
            for (String id : manager.getCameraIdList()) {
                Integer facing = manager.getCameraCharacteristics(id).get(
                    CameraCharacteristics.LENS_FACING);
                if (facing != null && facing == wanted)
                    return id;
            }
        } catch (CameraAccessException | RuntimeException error) {
            return null;
        }
        return null;
    }

    private void ask(Activity activity, int token, String id) {
        synchronized (lock) {
            if (token != generation || !"permission".equals(state))
                return;
        }
        if (activity.isFinishing() || window.get() != activity) {
            answered(token, id, false, null);
            return;
        }
        FragmentManager fragments = activity.getFragmentManager();
        Fragment old = fragments.findFragmentByTag(PERMISSION_TAG);
        if (old != null)
            fragments.beginTransaction().remove(old).commitAllowingStateLoss();
        Permission fragment = new Permission();
        fragment.camera = this;
        fragment.cameraId = id;
        fragment.generation = token;
        fragments.beginTransaction()
            .add(fragment, PERMISSION_TAG)
            .commitAllowingStateLoss();
        fragments.executePendingTransactions();
        fragment.requestPermissions(new String[] {Manifest.permission.CAMERA}, 1);
    }

    void answered(int token, String id, boolean granted, Activity activity) {
        boolean blocked = !granted && activity != null && Build.VERSION.SDK_INT >= 23
            && !activity.shouldShowRequestPermissionRationale(
                Manifest.permission.CAMERA);
        boolean accepted = granted && id != null;
        synchronized (lock) {
            if (token != generation || !"permission".equals(state))
                return;
            generation++;
            token = generation;
            state = accepted ? "starting" : "denied";
            reason = accepted ? "" : blocked ? "blocked" : "denied";
        }
        if (accepted)
            start(token, id);
    }

    private void start(int token, String id) {
        HandlerThread started = null;
        ImageReader frames = null;
        boolean attached = false;
        try {
            CameraCharacteristics traits = manager.getCameraCharacteristics(id);
            Integer orientation = traits.get(CameraCharacteristics.SENSOR_ORIENTATION);
            Integer facing = traits.get(CameraCharacteristics.LENS_FACING);
            StreamConfigurationMap map =
                traits.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP);
            Size size = map == null
                ? null
                : frameSize(map.getOutputSizes(ImageFormat.YUV_420_888));
            if (size == null) {
                fail(token, "unavailable");
                return;
            }
            started = new HandlerThread("ziran-camera");
            started.start();
            Handler cameraHandler = new Handler(started.getLooper());
            frames = ImageReader.newInstance(
                size.getWidth(), size.getHeight(), ImageFormat.YUV_420_888, 2);
            synchronized (lock) {
                if (token != generation) {
                    return;
                }
                attached = true;
                thread = started;
                handler = cameraHandler;
                reader = frames;
                sensorOrientation = orientation == null ? 90 : orientation;
                front =
                    facing != null && facing == CameraCharacteristics.LENS_FACING_FRONT;
                lastFrame = 0;
            }
            frames.setOnImageAvailableListener(
                source -> frame(source, token), cameraHandler);
            if (liveView) {
                Activity activity = window.get();
                if (activity == null) {
                    fail(token, "stopped");
                    return;
                }
                activity.runOnUiThread(() -> attach(activity, token, size));
            }
            manager.openCamera(id, new CameraDevice.StateCallback() {
                @Override
                public void onOpened(CameraDevice camera) {
                    opened(token, camera);
                }

                @Override
                public void onDisconnected(CameraDevice camera) {
                    camera.close();
                    fail(token, "stopped");
                }

                @Override
                public void onError(CameraDevice camera, int error) {
                    camera.close();
                    fail(token,
                        error == ERROR_CAMERA_IN_USE
                                || error == ERROR_MAX_CAMERAS_IN_USE
                            ? "busy"
                            : error == ERROR_CAMERA_DISABLED ? "disabled"
                                                             : "camera");
                }
            }, cameraHandler);
        } catch (SecurityException error) {
            fail(token, "denied");
        } catch (CameraAccessException | RuntimeException error) {
            fail(token, "camera");
        } finally {
            if (!attached) {
                if (frames != null)
                    frames.close();
                if (started != null)
                    started.quitSafely();
            }
        }
    }

    private static Size frameSize(Size[] sizes) {
        Size best = null;
        if (sizes == null)
            return null;
        for (Size size : sizes) {
            int width = Math.max(size.getWidth(), size.getHeight());
            int height = Math.min(size.getWidth(), size.getHeight());
            if (width > FRAME_WIDTH || height > FRAME_HEIGHT)
                continue;
            if (best == null
                || (long) size.getWidth() * size.getHeight()
                    > (long) best.getWidth() * best.getHeight())
                best = size;
        }
        return best;
    }

    // Let Camera2 feed the compositor directly. The independent ImageReader
    // supplies gray samples to the scanner, never timing the live view.
    private void attach(Activity activity, int token, Size size) {
        FrameLayout root = activity.findViewById(android.R.id.content);
        if (root == null || activity.isFinishing() || activity != window.get()) {
            fail(token, "stopped");
            return;
        }
        SurfaceView target = new SurfaceView(activity) {
            @Override protected void onMeasure(int w, int h) {
                boolean turn = displayRotation() % 180 != 0;
                int width = turn ? size.getHeight() : size.getWidth();
                int height = turn ? size.getWidth() : size.getHeight();
                float scale = Math.min(MeasureSpec.getSize(w) * .94f / width,
                    MeasureSpec.getSize(h) * .72f / height);
                setMeasuredDimension(Math.round(width * scale), Math.round(height * scale));
            }
        };
        synchronized (lock) {
            if (token != generation) return;
            view = target;
        }
        target.setZOrderMediaOverlay(true);
        target.getHolder().setFixedSize(size.getWidth(), size.getHeight());
        target.getHolder().addCallback(new SurfaceHolder.Callback() {
            public void surfaceCreated(SurfaceHolder holder) {}
            public void surfaceChanged(SurfaceHolder holder, int format, int w, int h) {
                synchronized (lock) {
                    if (token != generation) return;
                    display = holder.getSurface();
                    handler.post(() -> configure(token));
                }
            }
            public void surfaceDestroyed(SurfaceHolder holder) { fail(token, "stopped"); }
        });
        root.addView(target, new FrameLayout.LayoutParams(-1, -1, Gravity.CENTER));
    }

    private void opened(int token, CameraDevice camera) {
        synchronized (lock) {
            if (token != generation) {
                camera.close();
                return;
            }
            device = camera;
        }
        configure(token);
    }

    private void configure(int token) {
        ImageReader frames;
        CameraDevice camera;
        Surface output;
        synchronized (lock) {
            if (token != generation || configuring || device == null || (liveView && display == null)) return;
            configuring = true;
            frames = reader;
            camera = device;
            output = display;
        }
        try {
            camera.createCaptureSession(output == null ? Collections.singletonList(frames.getSurface())
                    : Arrays.asList(frames.getSurface(), output),
                new CameraCaptureSession.StateCallback() {
                    @Override
                    public void onConfigured(CameraCaptureSession configured) {
                        configuredSession(token, camera, configured, frames, output);
                    }

                    @Override
                    public void onConfigureFailed(CameraCaptureSession failed) {
                        failed.close();
                        fail(token, "camera");
                    }
                },
                null);
        } catch (CameraAccessException | RuntimeException error) {
            fail(token, "camera");
        }
    }

    private void configuredSession(int token, CameraDevice camera,
        CameraCaptureSession configured, ImageReader frames, Surface output) {
        synchronized (lock) {
            if (token != generation) {
                configured.close();
                return;
            }
            session = configured;
        }
        try {
            CaptureRequest.Builder request =
                camera.createCaptureRequest(CameraDevice.TEMPLATE_PREVIEW);
            request.addTarget(frames.getSurface());
            if (output != null) request.addTarget(output);
            request.set(CaptureRequest.CONTROL_MODE, CaptureRequest.CONTROL_MODE_AUTO);
            int[] focus = manager.getCameraCharacteristics(camera.getId())
                              .get(CameraCharacteristics.CONTROL_AF_AVAILABLE_MODES);
            if (has(focus, CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_PICTURE))
                request.set(CaptureRequest.CONTROL_AF_MODE,
                    CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_PICTURE);
            else if (has(focus, CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_VIDEO))
                request.set(CaptureRequest.CONTROL_AF_MODE,
                    CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_VIDEO);
            configured.setRepeatingRequest(request.build(), null, null);
        } catch (CameraAccessException | RuntimeException error) {
            fail(token, "camera");
            return;
        }
        synchronized (lock) {
            if (token == generation && "starting".equals(state))
                state = "live";
        }
    }

    private static boolean has(int[] modes, int mode) {
        if (modes == null)
            return false;
        for (int value : modes) {
            if (value == mode)
                return true;
        }
        return false;
    }

    private void frame(ImageReader source, int token) {
        Image image;
        try {
            image = source.acquireLatestImage();
        } catch (RuntimeException error) {
            return;
        }
        if (image == null)
            return;
        try {
            long now = SystemClock.uptimeMillis();
            int rotation;
            boolean mirror, streaming;
            synchronized (lock) {
                if (token != generation || now - lastFrame < FRAME_INTERVAL)
                    return;
                lastFrame = now;
                rotation = displayRotation();
                mirror = front;
                streaming = liveView;
            }
            int width = image.getWidth();
            int height = image.getHeight();
            Image.Plane[] planes = image.getPlanes();
            byte[] gray = lumaPlane(planes[0], width, height);
            Preview picture = streaming ? null : preview(planes, gray, width, height, rotation, mirror);
            synchronized (lock) {
                if (token != generation)
                    return;
                sequence++;
                luma = gray;
                preview = streaming ? null : picture.jpeg;
                previewWidth = streaming ? (rotation % 180 == 0 ? width : height) : picture.width;
                previewHeight = streaming ? (rotation % 180 == 0 ? height : width) : picture.height;
                frameRotation = rotation;
            }
        } catch (RuntimeException error) {
            fail(token, "camera");
        } finally {
            image.close();
        }
    }

    private int displayRotation() {
        Activity activity = window.get();
        int degrees = 0;
        if (activity != null) {
            switch (activity.getWindowManager().getDefaultDisplay().getRotation()) {
                case Surface.ROTATION_90:
                    degrees = 90;
                    break;
                case Surface.ROTATION_180:
                    degrees = 180;
                    break;
                case Surface.ROTATION_270:
                    degrees = 270;
                    break;
                default:
                    break;
            }
        }
        return front ? (sensorOrientation + degrees) % 360
                     : (sensorOrientation - degrees + 360) % 360;
    }

    private static byte[] lumaPlane(Image.Plane plane, int width, int height) {
        ByteBuffer buffer = plane.getBuffer();
        int rowStride = plane.getRowStride();
        int pixelStride = plane.getPixelStride();
        byte[] gray = new byte[8 + width * height];
        gray[0] = (byte) width;
        gray[1] = (byte) (width >> 8);
        gray[2] = (byte) (width >> 16);
        gray[3] = (byte) (width >> 24);
        gray[4] = (byte) height;
        gray[5] = (byte) (height >> 8);
        gray[6] = (byte) (height >> 16);
        gray[7] = (byte) (height >> 24);
        if (pixelStride == 1) {
            for (int y = 0; y < height; y++) {
                buffer.position(y * rowStride);
                buffer.get(gray, 8 + y * width, width);
            }
        } else {
            for (int y = 0; y < height; y++) {
                for (int x = 0; x < width; x++)
                    gray[8 + y * width + x] =
                        buffer.get(y * rowStride + x * pixelStride);
            }
        }
        return gray;
    }

    private static final class Preview {
        final byte[] jpeg;
        final int width;
        final int height;

        Preview(byte[] jpeg, int width, int height) {
            this.jpeg = jpeg;
            this.width = width;
            this.height = height;
        }
    }

    private static Preview preview(Image.Plane[] planes, byte[] gray, int width,
        int height, int rotation, boolean mirror) {
        int step =
            Math.max(1, (Math.max(width, height) + PREVIEW_EDGE - 1) / PREVIEW_EDGE);
        int sampledWidth = width / step;
        int sampledHeight = height / step;
        boolean turned = rotation == 90 || rotation == 270;
        int outWidth = turned ? sampledHeight : sampledWidth;
        int outHeight = turned ? sampledWidth : sampledHeight;
        ByteBuffer uBuffer = planes[1].getBuffer();
        ByteBuffer vBuffer = planes[2].getBuffer();
        int chromaRow = planes[1].getRowStride();
        int chromaPixel = planes[1].getPixelStride();
        int[] colors = new int[outWidth * outHeight];
        for (int oy = 0; oy < outHeight; oy++) {
            for (int ox = 0; ox < outWidth; ox++) {
                int column = mirror ? outWidth - 1 - ox : ox;
                int sx;
                int sy;
                switch (rotation) {
                    case 90:
                        sx = oy;
                        sy = sampledHeight - 1 - column;
                        break;
                    case 180:
                        sx = sampledWidth - 1 - column;
                        sy = sampledHeight - 1 - oy;
                        break;
                    case 270:
                        sx = sampledWidth - 1 - oy;
                        sy = column;
                        break;
                    default:
                        sx = column;
                        sy = oy;
                        break;
                }
                int x = sx * step;
                int y = sy * step;
                int chroma = (y / 2) * chromaRow + (x / 2) * chromaPixel;
                int luminance = gray[8 + y * width + x] & 255;
                int u = (uBuffer.get(chroma) & 255) - 128;
                int v = (vBuffer.get(chroma) & 255) - 128;
                int red = clamp(luminance + ((91881 * v) >> 16));
                int green = clamp(luminance - ((22554 * u + 46802 * v) >> 16));
                int blue = clamp(luminance + ((116130 * u) >> 16));
                colors[oy * outWidth + ox] = 0xff000000 | red << 16 | green << 8 | blue;
            }
        }
        Bitmap bitmap =
            Bitmap.createBitmap(colors, outWidth, outHeight, Bitmap.Config.ARGB_8888);
        ByteArrayOutputStream jpeg =
            new ByteArrayOutputStream(outWidth * outHeight / 4);
        bitmap.compress(Bitmap.CompressFormat.JPEG, PREVIEW_QUALITY, jpeg);
        bitmap.recycle();
        return new Preview(jpeg.toByteArray(), outWidth, outHeight);
    }

    private static int clamp(int value) {
        return value < 0 ? 0 : value > 255 ? 255 : value;
    }

    private String poll() {
        synchronized (lock) {
            return statusLocked(true);
        }
    }

    private String settings() {
        Activity activity = window.get();
        if (activity == null || activity.isFinishing())
            return failure("unavailable");
        activity.runOnUiThread(() -> {
            try {
                activity.startActivity(
                    new Intent(Settings.ACTION_APPLICATION_DETAILS_SETTINGS,
                        Uri.fromParts("package", context.getPackageName(), null)));
            } catch (ActivityNotFoundException ignored) {
            }
        });
        return status(false);
    }

    private int set(String next, String why) {
        synchronized (lock) {
            generation++;
            state = next;
            reason = why;
            return generation;
        }
    }

    private void fail(int token, String why) {
        stop(token, true, "error", why);
    }

    private void stop(String next, String why) {
        stop(0, false, next, why);
    }

    private void stop(int token, boolean conditional, String next, String why) {
        SurfaceView oldView;
        HandlerThread oldThread;
        Handler oldHandler;
        ImageReader oldReader;
        CameraDevice oldDevice;
        CameraCaptureSession oldSession;
        synchronized (lock) {
            if (conditional && token != generation)
                return;
            generation++;
            state = next;
            reason = why;
            oldView = view;
            view = null;
            display = null;
            configuring = false;
            oldThread = thread;
            oldHandler = handler;
            oldReader = reader;
            oldDevice = device;
            oldSession = session;
            thread = null;
            handler = null;
            reader = null;
            device = null;
            session = null;
            luma = null;
            preview = null;
            polledLuma = null;
            polledPreview = null;
            frameRotation = 0;
        }
        if (oldView != null) new Handler(android.os.Looper.getMainLooper()).post(() -> {
            if (oldView.getParent() instanceof ViewGroup)
                ((ViewGroup) oldView.getParent()).removeView(oldView);
        });
        Runnable release = () -> {
            if (oldSession != null)
                oldSession.close();
            if (oldDevice != null)
                oldDevice.close();
            if (oldReader != null)
                oldReader.close();
        };
        if (oldHandler == null || !oldHandler.post(release))
            release.run();
        if (oldThread != null)
            oldThread.quitSafely();
    }

    private String status(boolean frame) {
        synchronized (lock) {
            return statusLocked(frame);
        }
    }

    private String statusLocked(boolean frame) {
        JSONObject result = new JSONObject();
        try {
            result.put("state", state);
            if (!reason.isEmpty())
                result.put("reason", reason);
            if (frame && "live".equals(state) && luma != null) {
                polledLuma = luma;
                polledPreview = preview;
                result.put("frame", sequence);
                if (liveView) result.put("view", "surface");
                result.put("width", previewWidth);
                result.put("height", previewHeight);
                result.put("rotation", frameRotation);
            }
        } catch (JSONException error) {
            throw new IllegalStateException(error);
        }
        return result.toString();
    }

    private static String failure(String why) {
        JSONObject result = new JSONObject();
        try {
            result.put("state", "error");
            result.put("reason", why);
        } catch (JSONException error) {
            throw new IllegalStateException(error);
        }
        return result.toString();
    }
}
