package org.chopinlab.camera;

import android.app.Activity;
import android.content.pm.PackageManager;
import android.graphics.ImageFormat;
import android.hardware.camera2.CameraAccessException;
import android.hardware.camera2.CameraCharacteristics;
import android.hardware.camera2.CameraDevice;
import android.hardware.camera2.CameraManager;
import android.hardware.camera2.params.StreamConfigurationMap;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.util.Size;
import android.view.Gravity;
import android.widget.TextView;

/** Enumerate through Camera2, optionally open and immediately close one
 * device. This activity never creates a capture session or an output. */
public final class Check extends Activity {
    private final Handler ui = new Handler(Looper.getMainLooper());
    private static final String TAG = "ChopinCamCheck";
    private boolean done, started;

    private void finishTest(String result) {
        if (done) return;
        done = true;
        ui.removeCallbacksAndMessages(null);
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
        ui.postDelayed(() -> finishTest("timeout"), 9000);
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
                    camera.close();
                    finishTest("opened_and_close_requested");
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
