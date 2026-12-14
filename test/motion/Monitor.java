package org.chopinlab.motionprobe;

import android.app.Activity;
import android.os.Bundle;
import android.view.Gravity;
import android.widget.TextView;

public final class Monitor extends Activity {
    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        TextView text=new TextView(this);
        text.setTextSize(18);
        text.setKeepScreenOn(true);
        text.setGravity(Gravity.CENTER);
        text.setText("Chopin 传感器测试\n\n检查事件和时间戳\n不保存运动轨迹");
        setContentView(text);
    }
}
