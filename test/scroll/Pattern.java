package org.chopinlab.scroll;

import android.app.Activity;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.os.Bundle;
import android.os.SystemClock;
import android.view.View;
import android.view.WindowInsets;
import android.view.WindowManager;

/** Full-screen local reference. Distinct channel order, column, row and half. */
public final class Pattern extends Activity {
    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        final boolean sweep = getIntent().getBooleanExtra("sweep", false);
        final long initial = SystemClock.uptimeMillis();
        if (sweep) {
            setTurnScreenOn(true);
            setShowWhenLocked(true);
        }
        WindowManager.LayoutParams lp = getWindow().getAttributes();
        lp.screenBrightness = 0.12f;
        lp.flags |= WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON;
        lp.layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS;
        getWindow().setAttributes(lp);
        getWindow().setDecorFitsSystemWindows(false);
        final Paint ink = new Paint();
        View grid = new View(this) {
            @Override protected void onDraw(Canvas canvas) {
                for (int y=0; y<12; ++y) for (int x=0; x<12; ++x) {
                    int r=29 + 13*x, g=34 + 11*y, b=49 + 8*((x*5 + y*3) % 13);
                    ink.setARGB(255, r, g, b);
                    canvas.drawRect(x*90, y*200, x*90+90, y*200+200, ink);
                }
                if (sweep) {
                    // One vertical bar crosses both RDMA paths and all four copy bands.
                    long ms = SystemClock.uptimeMillis() - initial;
                    int x = (int)(ms * 3 / 4 % (getWidth() + 42)) - 42;
                    ink.setColor(0xffe7fcdf);
                    canvas.drawRect(x, 0, x + 42, getHeight(), ink);
                    postInvalidateOnAnimation();
                }
            }
        };
        setContentView(grid);
        getWindow().getInsetsController().hide(WindowInsets.Type.systemBars());
        grid.postDelayed(this::finishAndRemoveTask, 14000);
    }
}
