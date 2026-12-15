package org.chopinlab.camera;

import android.app.Activity;
import android.content.pm.PackageManager;
import android.graphics.ImageFormat;
import android.hardware.camera2.CameraAccessException;
import android.hardware.camera2.CameraCaptureSession;
import android.hardware.camera2.CameraCharacteristics;
import android.hardware.camera2.CameraDevice;
import android.hardware.camera2.CameraManager;
import android.hardware.camera2.params.StreamConfigurationMap;
import android.hardware.camera2.params.SessionConfiguration;
import android.hardware.camera2.params.OutputConfiguration;
import android.media.ImageReader;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.util.Size;
import android.view.Gravity;
import android.widget.TextView;
import java.util.Collections;

/** Observe Camera2 lifecycle callbacks. The optional session test checks
 * stream configuration without submitting any capture requests. */
public final class Check extends Activity {
    private final Handler ui = new Handler(Looper.getMainLooper());
    private static final String TAG = "ChopinCamCheck";
    private boolean done, started;
    private CameraDevice device;
    private ImageReader sink;
    private boolean closing, configured;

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
        label.setText("Chopin  ·  Camera2\n正在检查相机接口，不采集画面");
        label.setGravity(Gravity.CENTER);
        label.setTextSize(18);
        label.setKeepScreenOn(true);
        setContentView(label);
        ui.postDelayed(() -> finishTest("timeout"), 12000);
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

    private void configure() {
        if (done || device == null) return;
        try {
            sink = ImageReader.newInstance(640,480,ImageFormat.YUV_420_888,2);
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
                Log.i(TAG, "facing=" + side + " jpeg=" + biggest(map, ImageFormat.JPEG) +
                     " yuv=" + biggest(map, ImageFormat.YUV_420_888) + " angle=" +
                     c.get(CameraCharacteristics.SENSOR_ORIENTATION));
                if (side.equals(target) && !side.equals("other")) pick = id;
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
                    finishTest(configured ? "configured_and_closed" : "opened_and_closed");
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
