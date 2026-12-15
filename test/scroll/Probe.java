package org.chopinlab.scroll;

import android.app.Instrumentation;
import android.content.Intent;
import android.os.Bundle;
import android.os.SystemClock;
import java.util.Arrays;

public final class Probe extends Instrumentation {
    private final Bundle result = new Bundle();
    private ListMotion host;
    private long[] samples;
    private float hz;

    @Override public void onCreate(Bundle args) {
        super.onCreate(args);
        start();
    }
    @Override public void onStart() {
        int success = 0;
        try {
            host = (ListMotion)startActivitySync(new Intent(getTargetContext(), ListMotion.class)
                    .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
            // startActivitySync uses an IdleHandler. At high refresh rates
            // a continuous traversal can otherwise starve the initial handoff.
            runOnMainSync(host::startMotion);
            SystemClock.sleep(1000);
            runOnMainSync(() -> {
                hz = host.getDisplay().getRefreshRate();
                host.measuring = host.hasWindowFocus() && host.getWindow().getDecorView().isHardwareAccelerated();
            });
            SystemClock.sleep(5200);
            runOnMainSync(() -> samples = host.stop());
            result.putInt("draws", samples.length);
            result.putFloat("mode_hz", hz);
            if (samples.length > 20) {
                int n = samples.length - 1, late = 0;
                long[] step = new long[n];
                for (int i=0; i<n; i++) {
                    step[i] = (samples[i+1] - samples[i]) / 1000;
                    if (step[i] > 1500000. / hz) late++;
                }
                Arrays.sort(step);
                result.putDouble("draws_per_s", 1000000000. * n / (samples[n] - samples[0]));
                result.putInt("gaps_over_1_5_periods", late);
                result.putLong("median_us", step[n/2]);
                result.putLong("p95_us", step[95*n/100]);
                success = -1;
            }
        } catch (Exception e) {
            result.putString("error", e.toString());
        } finally {
            if (host != null) host.finishAndRemoveTask();
        }
        finish(success, result);
    }
}
