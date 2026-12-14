package org.chopinlab.motionprobe;

import android.app.Activity;
import android.app.Instrumentation;
import android.content.Intent;
import android.hardware.Sensor;
import android.hardware.SensorEvent;
import android.hardware.SensorEventListener;
import android.hardware.SensorManager;
import android.os.Bundle;
import android.os.SystemClock;

/** Collect Android framework events in the foreground. No files or permissions. */
public final class Probe extends Instrumentation implements SensorEventListener {
    private int type,count,bad,changed;
    private long prev,first,largestGap;
    private double sum,last;

    @Override public void onCreate(Bundle args) {
        super.onCreate(args);
        type=Integer.parseInt(args.getString("type","1"));
        start();
    }

    @Override public void onAccuracyChanged(Sensor s,int accuracy) {}

    @Override public synchronized void onSensorChanged(SensorEvent event) {
        long age=SystemClock.elapsedRealtimeNanos()-event.timestamp;
        double v=event.values[0];
        if (type!=Sensor.TYPE_LIGHT) {
            double y=event.values[1],z=event.values[2];
            v=Math.sqrt(v*v+y*y+z*z);
        }
        if (age < -20000000L || age > 5000000000L || event.timestamp<=prev ||
                event.sensor.getType()!=type || !Double.isFinite(v)) {
            bad++;
            return;
        }
        if (prev!=0) {
            largestGap=Math.max(largestGap,event.timestamp-prev);
            if (last!=v) changed++;
        } else first=event.timestamp;
        last=v;
        prev=event.timestamp;
        sum+=v;
        ++count;
    }

    @Override public void onStart() {
        Bundle result=new Bundle();
        SensorManager manager=getTargetContext().getSystemService(SensorManager.class);
        Activity ui=null;
        int code=0;
        try {
            if (type!=Sensor.TYPE_ACCELEROMETER && type!=Sensor.TYPE_GYROSCOPE &&
                    type!=Sensor.TYPE_MAGNETIC_FIELD && type!=Sensor.TYPE_LIGHT)
                throw new IllegalArgumentException("unsupported test");
            result.putInt("type",type);
            if (android.os.Process.myUid()<10000) throw new IllegalStateException("UID");
            Sensor s=manager.getDefaultSensor(type);
            if (s==null) throw new IllegalStateException("absent");
            result.putString("name",s.getName());
            ui=startActivitySync(new Intent(getTargetContext(),Monitor.class)
                    .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
            waitForIdleSync();
            for (int tick=0;tick<15 && !ui.hasWindowFocus();tick++) Thread.sleep(100);
            if (!ui.hasWindowFocus()) throw new IllegalStateException("not foreground");
            if (!manager.registerListener(this,s,20000,0)) throw new IllegalStateException("registration");
            Thread.sleep(2600);
            manager.unregisterListener(this);
            if (!ui.hasWindowFocus()) throw new IllegalStateException("lost focus");
            synchronized (this) {
                result.putInt("samples",count);
                result.putInt("invalid",bad);
                result.putInt("changed",changed);
                result.putLong("spanMs",(prev-first)/1000000);
                result.putLong("maxGapMs",largestGap/1000000);
                double mean=sum/Math.max(count,1);
                result.putDouble("meanMagnitude",mean);
                if (bad>0 || count<1) throw new IllegalStateException("invalid events");
                if (type!=Sensor.TYPE_LIGHT && (count<20 || changed<3 || prev-first<1000000000L))
                    throw new IllegalStateException("insufficient live samples");
                if (type==Sensor.TYPE_ACCELEROMETER && (mean<7 || mean>13))
                    throw new IllegalStateException("gravity scale");
                if (type==Sensor.TYPE_MAGNETIC_FIELD && (mean<1 || mean>1000))
                    throw new IllegalStateException("magnetic scale");
                if (type==Sensor.TYPE_LIGHT && mean<0) throw new IllegalStateException("negative lux");
            }
            code=-1;
        } catch (Exception ex) {
            result.putString("error",ex.toString());
        } finally {
            manager.unregisterListener(this);
            if (ui!=null) ui.finishAndRemoveTask();
        }
        finish(code,result);
    }
}
