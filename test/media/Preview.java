package org.chopinlab.mediaprobe;

import android.app.Activity;
import android.os.Bundle;
import android.view.Gravity;
import android.view.SurfaceView;
import android.view.WindowManager;
import android.widget.FrameLayout;
import android.widget.TextView;

public class Preview extends Activity {
    SurfaceView panel;
    @Override protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        FrameLayout layout=new FrameLayout(this);
        layout.setKeepScreenOn(true);
        WindowManager.LayoutParams params=getWindow().getAttributes();
        params.screenBrightness=0.08f;
        getWindow().setAttributes(params);
        panel=new SurfaceView(this);
        int width=getResources().getDisplayMetrics().widthPixels;
        layout.addView(panel,new FrameLayout.LayoutParams(width,width*9/16,Gravity.CENTER));
        TextView title=new TextView(this);
        title.setText("Chopin  ·  本地视频解码测试");
        title.setTextSize(18);
        title.setGravity(Gravity.CENTER);
        layout.addView(title,new FrameLayout.LayoutParams(-1,Math.max(120,width/3),Gravity.TOP));
        setContentView(layout);
    }
}
