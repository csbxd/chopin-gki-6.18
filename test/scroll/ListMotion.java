package org.chopinlab.scroll;

import android.app.Activity;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.os.Bundle;
import android.view.Choreographer;
import android.view.View;
import android.view.WindowManager;

/** A local scrolling pattern. Slanted stripes span both outputs and all rows. */
public final class ListMotion extends Activity {
    private final long[] stamps = new long[1200];
    private int count = 0;
    private long origin;
    private Stripes stripes;
    boolean measuring;

    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        WindowManager.LayoutParams p = getWindow().getAttributes();
        p.screenBrightness = 0.12f;
        p.flags |= WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON;
        getWindow().setAttributes(p);
        stripes = new Stripes();
        setContentView(stripes);
    }

    final class Stripes extends View implements Choreographer.FrameCallback {
        final Paint ink = new Paint(Paint.ANTI_ALIAS_FLAG);
        private long callback;
        Stripes() { super(ListMotion.this); }

        @Override protected void onAttachedToWindow() {
            super.onAttachedToWindow();
            Choreographer.getInstance().postFrameCallback(this);
        }
        @Override protected void onDetachedFromWindow() {
            Choreographer.getInstance().removeFrameCallback(this);
            super.onDetachedFromWindow();
        }
        @Override public void doFrame(long ns) {
            callback = ns;
            invalidate();
            Choreographer.getInstance().postFrameCallback(this);
        }
        @Override protected void onDraw(Canvas c) {
            long ns = callback;
            if (ns == 0) return;
            if (origin == 0) origin = ns;
            if (measuring && count < stamps.length && (count == 0 || ns > stamps[count-1]))
                stamps[count++] = ns;
            c.drawColor(0xff111922);
            float t = (ns - origin) * 1e-9f;
            float slide = (t * 1750) % 360;
            ink.setStrokeWidth(14);
            ink.setColor(0xff7197ac);
            for (float y = -900 - slide; y < getHeight() + 360; y += 180) {
                c.drawLine(0, y, getWidth(), y + 780, ink);
            }
            ink.setColor(0xffdfb682);
            ink.setStrokeWidth(8);
            for (float x = -360 - slide; x < getWidth() + 1000; x += 360)
                c.drawLine(x, 0, x - 880, getHeight(), ink);
        }
    }

    long[] stop() {
        measuring = false;
        return java.util.Arrays.copyOf(stamps, count);
    }
}
