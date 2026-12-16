package org.chopinlab.camera;

import android.app.Activity;
import android.content.pm.PackageManager;
import android.graphics.ImageFormat;
import android.hardware.camera2.CameraAccessException;
import android.hardware.camera2.CameraCaptureSession;
import android.hardware.camera2.CameraCharacteristics;
import android.hardware.camera2.CameraDevice;
import android.hardware.camera2.CameraManager;
import android.hardware.camera2.CaptureRequest;
import android.hardware.camera2.CaptureFailure;
import android.hardware.camera2.TotalCaptureResult;
import android.hardware.camera2.params.StreamConfigurationMap;
import android.hardware.camera2.params.SessionConfiguration;
import android.hardware.camera2.params.OutputConfiguration;
import android.media.ImageReader;
import android.media.Image;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.util.Size;
import android.view.Gravity;
import android.widget.TextView;
import java.util.Collections;
import java.nio.ByteBuffer;

/** Observe Camera2 lifecycle callbacks. Only the explicit chart mode requests
 * frames, with the kernel's OV test pattern enforced. No storage. */
public final class Check extends Activity {
    private final Handler ui = new Handler(Looper.getMainLooper());
    private static final String TAG = "ChopinCamCheck";
    private boolean done, started;
    private CameraDevice device;
    private ImageReader sink;
    private boolean closing, configured, chart, jpegMode, received;
    private int requested = 1, reqWidth = 640, reqHeight = 480, images, completed;
    private long firstStamp, lastStamp;

    private void finishTest(String result) {
        if (done) return;
        done = true;
        ui.removeCallbacksAndMessages(null);
        if (device != null) device.close();
        if (sink != null) sink.close();
        Log.i(TAG, "result=" + result);
        finishAndRemoveTask();
    }

    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        TextView label = new TextView(this);
        chart = getIntent().getBooleanExtra("chart", false);
        jpegMode = getIntent().getBooleanExtra("jpeg", false);
        reqWidth = Math.max(160, Math.min(4624, getIntent().getIntExtra("width", 640)));
        reqHeight = Math.max(120, Math.min(3472, getIntent().getIntExtra("height", 480)));
        if (chart) requested = Math.max(1, Math.min(12, getIntent().getIntExtra("frames", 1)));
        label.setText(chart ? "Chopin  ·  Camera2\n正在检查传感器内置彩条，不保存图像" :
            "Chopin  ·  Camera2\n正在检查相机接口，不采集画面");
        label.setGravity(Gravity.CENTER);
        label.setTextSize(18);
        label.setKeepScreenOn(true);
        setContentView(label);
        ui.postDelayed(() -> finishTest("timeout"), chart ? 18000 : 12000);
    }

    private String biggest(StreamConfigurationMap map, int fmt) {
        if (map == null) return "no_map";
        Size[] sizes = map.getOutputSizes(fmt);
        if (sizes == null || sizes.length == 0) return "none";
        Size best = sizes[0];
        for (Size s : sizes)
            if ((long)s.getWidth()*s.getHeight() > (long)best.getWidth()*best.getHeight())
                best = s;
        return best.toString();
    }

    private void closeCamera() {
        if (done || device == null || closing) return;
        closing = true;
        device.close();
    }

    private void closeChart(CameraCaptureSession session) {
        if (done || closing || received || images != requested || completed != requested) return;
        received = true;
        Log.i(TAG, "burst_images=" + images + " completed=" + completed
            + " interval_us=" + ((lastStamp - firstStamp) / 1000));
        ui.postDelayed(() -> { session.close(); closeCamera(); }, 180);
    }

    private void testChart(CameraCaptureSession session) {
        try {
            sink.setOnImageAvailableListener(source -> {
                if (done || received) return;
                try (Image im = source.acquireNextImage()) {
                    if (im == null) return;
                    long stamp = im.getTimestamp();
                    if (images > 0 && stamp <= lastStamp) {
                        finishTest("non_monotonic_timestamp");
                        return;
                    }
                    if (images == 0) firstStamp = stamp;
                    lastStamp = stamp;
                    images++;
                    if (jpegMode) {
                        if (im.getFormat() != ImageFormat.JPEG || im.getPlanes().length != 1) {
                            finishTest("bad_jpeg_layout");
                            return;
                        }
                        ByteBuffer buf = im.getPlanes()[0].getBuffer();
                        int len = buf.remaining();
                        int b0 = len >= 2 ? (buf.get(buf.position()) & 255) : -1;
                        int b1 = len >= 2 ? (buf.get(buf.position() + 1) & 255) : -1;
                        int e0 = len >= 2 ? (buf.get(buf.position() + len - 2) & 255) : -1;
                        int e1 = len >= 2 ? (buf.get(buf.position() + len - 1) & 255) : -1;
                        boolean valid = len >= 128 && b0 == 0xff && b1 == 0xd8 && e0 == 0xff && e1 == 0xd9;
                        Log.i(TAG, "jpeg=1 width=" + im.getWidth() + " height=" + im.getHeight()
                              + " bytes=" + len + " valid=" + (valid ? 1 : 0) + " index=" + images);
                        if (!valid) {
                            finishTest("bad_jpeg_markers");
                            return;
                        }
                    } else {
                        if (im.getFormat() != ImageFormat.YUV_420_888 || im.getWidth() != reqWidth ||
                            im.getHeight() != reqHeight || im.getPlanes().length != 3) {
                            finishTest("bad_layout");
                            return;
                        }
                        Image.Plane luma = im.getPlanes()[0];
                        ByteBuffer pixels = luma.getBuffer();
                        int levels = 0, low = 255, high = 0;
                        int stepY = Math.max(8, reqHeight / 30);
                        int stepX = Math.max(8, reqWidth / 40);
                        for (int y = stepY / 2; y < reqHeight; y += stepY) {
                            for (int x = stepX / 2; x < reqWidth; x += stepX) {
                                int offset = y * luma.getRowStride() + x * luma.getPixelStride();
                                int value = pixels.get(pixels.position() + offset) & 255;
                                levels |= 1 << (value / 16);
                                low = Math.min(low, value);
                                high = Math.max(high, value);
                            }
                        }
                        Log.i(TAG, "yuv=1 width=" + reqWidth + " height=" + reqHeight
                              + " luma_bins=" + Integer.bitCount(levels)
                              + " luma_range=" + (high-low) + " index=" + images);
                    }
                } catch (RuntimeException e) {
                    finishTest("reader_" + e.getClass().getSimpleName());
                    return;
                }
                closeChart(session);
            }, ui);
            CaptureRequest.Builder b = device.createCaptureRequest(
                jpegMode ? CameraDevice.TEMPLATE_STILL_CAPTURE : CameraDevice.TEMPLATE_PREVIEW);
            b.addTarget(sink.getSurface());
            b.set(CaptureRequest.FLASH_MODE, CaptureRequest.FLASH_MODE_OFF);
            b.set(CaptureRequest.CONTROL_AE_MODE, CaptureRequest.CONTROL_AE_MODE_ON);
            b.set(CaptureRequest.CONTROL_AF_MODE, CaptureRequest.CONTROL_AF_MODE_OFF);
            session.captureBurstRequests(Collections.nCopies(requested, b.build()), getMainExecutor(),
                new CameraCaptureSession.CaptureCallback() {
                    @Override public void onCaptureCompleted(CameraCaptureSession s, CaptureRequest r,
                                                              TotalCaptureResult result) {
                        completed++;
                        Log.i(TAG, "frame_complete=1 index=" + completed);
                        closeChart(s);
                    }
                    @Override public void onCaptureFailed(CameraCaptureSession s, CaptureRequest r,
                                                           CaptureFailure failure) {
                        Log.i(TAG, "frame_failed=1 reason=" + failure.getReason());
                        finishTest("request_failed");
                    }
                });
            Log.i(TAG, "submitted=1 count=" + requested);
        } catch (CameraAccessException e) {
            finishTest("request_access_" + e.getReason());
        } catch (RuntimeException e) {
            finishTest("request_" + e.getClass().getSimpleName());
        }
    }

    private void configure() {
        if (done || device == null) return;
        try {
            sink = ImageReader.newInstance(reqWidth, reqHeight,
                jpegMode ? ImageFormat.JPEG : ImageFormat.YUV_420_888,
                requested == 1 ? 2 : 4);
            OutputConfiguration target = new OutputConfiguration(sink.getSurface());
            device.createCaptureSession(new SessionConfiguration(SessionConfiguration.SESSION_REGULAR,
                Collections.singletonList(target), getMainExecutor(), new CameraCaptureSession.StateCallback(){
                @Override public void onConfigureFailed(CameraCaptureSession session) {
                    session.close();
                    finishTest("configuration_failed");
                }
                @Override public void onConfigured(CameraCaptureSession session) {
                    configured = true;
                    Log.i(TAG, "configured=1");
                    if (chart) {
                        testChart(session);
                        return;
                    }
                    session.close();
                    closeCamera();
                }
            }));
        } catch (CameraAccessException e) {
            finishTest("configuration_error_" + e.getReason());
        } catch (RuntimeException e) {
            finishTest("configuration_" + e.getClass().getSimpleName());
        }
    }

    @Override protected void onDestroy() {
        if (!done) finishTest("destroyed");
        super.onDestroy();
    }

    @Override public void onWindowFocusChanged(boolean focused) {
        super.onWindowFocusChanged(focused);
        if (done || started || !focused) return;
        started = true;
        String target = getIntent().getStringExtra("open");
        CameraManager m = getSystemService(CameraManager.class);
        try {
            String[] ids = m.getCameraIdList();
            Log.i(TAG, "devices=" + ids.length);
            String pick = null;
            for (String id : ids) {
                CameraCharacteristics c = m.getCameraCharacteristics(id);
                Integer direction = c.get(CameraCharacteristics.LENS_FACING);
                if (direction == null) continue;
                String side = direction == CameraCharacteristics.LENS_FACING_BACK ? "back" :
                              direction == CameraCharacteristics.LENS_FACING_FRONT ? "front" : "other";
                StreamConfigurationMap map = c.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP);
                Log.i(TAG, "id=" + id + " facing=" + side + " jpeg=" + biggest(map, ImageFormat.JPEG) +
                     " yuv=" + biggest(map, ImageFormat.YUV_420_888) + " angle=" +
                     c.get(CameraCharacteristics.SENSOR_ORIENTATION));
                if (id.equals(target)) pick = id;
                else if (pick == null && side.equals(target) && !side.equals("other")) pick = id;
            }
            if (target == null) { finishTest("listed"); return; }
            if (pick == null) { finishTest("absent"); return; }
            if (checkSelfPermission(android.Manifest.permission.CAMERA) != PackageManager.PERMISSION_GRANTED) {
                finishTest("no_permission");
                return;
            }
            m.openCamera(pick, getMainExecutor(), new CameraDevice.StateCallback() {
                @Override public void onOpened(CameraDevice camera) {
                    if (done) { camera.close(); return; }
                    device = camera;
                    Log.i(TAG, "opened=1");
                    if (getIntent().getBooleanExtra("configure", false)) {
                        ui.postDelayed(Check.this::configure, 600);
                    } else {
                        ui.postDelayed(Check.this::closeCamera, 1500);
                    }
                }
                @Override public void onClosed(CameraDevice camera) {
                    if (!closing) { finishTest("unexpected_close"); return; }
                    device = null;
                    finishTest(received ? "frame_and_closed" :
                               configured ? "configured_and_closed" : "opened_and_closed");
                }
                @Override public void onDisconnected(CameraDevice camera) {
                    camera.close();
                    finishTest("disconnected");
                }
                @Override public void onError(CameraDevice camera, int code) {
                    camera.close();
                    finishTest("error_" + code);
                }
            });
        } catch (CameraAccessException e) {
            finishTest("access_" + e.getReason());
        } catch (RuntimeException e) {
            finishTest(e.getClass().getSimpleName());
        }
    }
}
