// SPDX-License-Identifier: Apache-2.0
package org.chopinlab.side;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.hardware.fingerprint.FingerprintManager;

/** Checks framework visibility only. Never starts authentication or enumerates enrollments. */
@SuppressWarnings("deprecation")
public final class Hardware extends BroadcastReceiver {
    @Override public void onReceive(Context context, Intent intent) {
        if (!"org.chopinlab.side.HARDWARE".equals(intent.getAction())) return;
        PackageManager pm = context.getPackageManager();
        boolean declared = pm.hasSystemFeature(PackageManager.FEATURE_FINGERPRINT);
        FingerprintManager fp = context.getSystemService(FingerprintManager.class);
        try {
            boolean detected = fp != null && fp.isHardwareDetected();
            setResult(detected ? 1 : 0, "declared=" + declared + " hardware=" + detected, null);
        } catch (RuntimeException e) {
            setResult(-1, "unavailable", null);
        }
    }
}
