package org.chopinlab.micprobe;

import android.app.Activity;
import android.os.Bundle;
import android.view.Gravity;
import android.widget.TextView;

public class Monitor extends Activity {
    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        TextView message=new TextView(this);
        message.setGravity(Gravity.CENTER);
        message.setText("Chopin 音频测试\n\n检测内置扬声器与主麦\n仅在本机计算测试音强度，不保存录音");
        message.setTextSize(18);
        message.setKeepScreenOn(true);
        setContentView(message);
    }
}
