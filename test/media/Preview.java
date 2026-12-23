package org.chopinlab.mediaprobe;

import android.app.Activity;
import android.content.Intent;
import android.os.Bundle;
import android.view.Gravity;
import android.view.SurfaceView;
import android.view.WindowManager;
import android.widget.FrameLayout;
import android.widget.TextView;

public class Preview extends Activity {
    SurfaceView panel;
    private int scale;

    void switchLayout(int step) {
        int phase=step%4;
        scale=phase==0?45:phase==2?38:100;
        setRequestedOrientation(phase==1 || phase==2
                ?android.content.pm.ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE
                :android.content.pm.ActivityInfo.SCREEN_ORIENTATION_PORTRAIT);
        fitPanel(getWindow().getDecorView().getWidth(),getWindow().getDecorView().getHeight());
    }

    private void fitPanel(int width,int height) {
        int target=Math.min(width,height*16/9)*scale/100;
        if (target>0 && target!=panel.getLayoutParams().width)
            panel.setLayoutParams(new FrameLayout.LayoutParams(target,target*9/16,Gravity.CENTER));
    }

    @Override protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        Intent args=getIntent();
        if (args.getBooleanExtra("showOnLock",false)) {
            setShowWhenLocked(true);
            setTurnScreenOn(true);
        }
        if (args.getBooleanExtra("landscape",false))
            setRequestedOrientation(android.content.pm.ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE);
        FrameLayout layout=new FrameLayout(this);
        layout.setKeepScreenOn(true);
        WindowManager.LayoutParams params=getWindow().getAttributes();
        params.screenBrightness=0.08f;
        getWindow().setAttributes(params);
        panel=new SurfaceView(this);
        scale=args.getIntExtra("scale",100);
        layout.addView(panel,new FrameLayout.LayoutParams(1,1,Gravity.CENTER));
        layout.addOnLayoutChangeListener((v,x,y,right,bottom,ox,oy,or,ob)->
                fitPanel(right-x,bottom-y));
        TextView title=new TextView(this);
        title.setText("Chopin  ·  本地视频解码测试");
        title.setTextSize(18);
        title.setGravity(Gravity.CENTER);
        layout.addView(title,new FrameLayout.LayoutParams(-1,Math.max(120,getResources().getDisplayMetrics().widthPixels/3),Gravity.TOP));
        setContentView(layout);
    }
}
