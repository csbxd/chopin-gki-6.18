package org.chopinlab.motionprobe;

import android.app.Activity;
import android.app.Instrumentation;
import android.content.Intent;
import android.hardware.Sensor;
import android.hardware.SensorEvent;
import android.hardware.SensorEventListener2;
import android.hardware.SensorManager;
import android.os.Bundle;
import android.os.SystemClock;

/** Collect Android framework events in the foreground. No files or permissions. */
public final class Probe extends Instrumentation implements SensorEventListener2 {
    private int type,count,bad,changed;
    private long prev,first,largestGap;
    private double sum,last,min=Double.POSITIVE_INFINITY,max=Double.NEGATIVE_INFINITY;
    private Sensor selected;
    private volatile int flushes;
    private boolean scalar() { return type==Sensor.TYPE_LIGHT || type==27 || type==82; }

    @Override public void onCreate(Bundle args) {
        super.onCreate(args);
        type=Integer.parseInt(args.getString("type","1"));
        start();
    }

    @Override public void onAccuracyChanged(Sensor s,int accuracy) {}
    @Override public void onFlushCompleted(Sensor s) {
        if (s==selected) flushes++;
    }

    @Override public synchronized void onSensorChanged(SensorEvent event) {
        long age=SystemClock.elapsedRealtimeNanos()-event.timestamp;
        double v=event.values[0];
        if (!scalar()) {
            double y=event.values[1],z=event.values[2];
            v=Math.sqrt(v*v+y*y+z*z);
        }
        if (age < -20000000L || age > 5000000000L || event.timestamp<=prev ||
                event.sensor!=selected || !Double.isFinite(v)) {
            bad++;
            return;
        }
        if (prev!=0) {
            largestGap=Math.max(largestGap,event.timestamp-prev);
            if (last!=v) changed++;
        } else first=event.timestamp;
        last=v;
        min=Math.min(min,v);
        max=Math.max(max,v);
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
                    type!=Sensor.TYPE_MAGNETIC_FIELD && !scalar())
                throw new IllegalArgumentException("unsupported test");
            result.putInt("type",type);
            if (android.os.Process.myUid()<10000) throw new IllegalStateException("UID");
            Sensor s=null;
            if (type==82) {
                for (Sensor candidate:manager.getSensorList(Sensor.TYPE_ALL))
                    if (candidate.getName().equalsIgnoreCase("LUX_B")) s=candidate;
            } else s=manager.getDefaultSensor(type);
            if (s==null) throw new IllegalStateException("absent");
            selected=s;
            result.putString("name",s.getName());
            ui=startActivitySync(new Intent(getTargetContext(),Monitor.class)
                    .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
            waitForIdleSync();
            for (int tick=0;tick<15 && !ui.hasWindowFocus();tick++) Thread.sleep(100);
            if (!ui.hasWindowFocus()) throw new IllegalStateException("not foreground");
            if (!manager.registerListener(this,s,20000,0)) throw new IllegalStateException("registration");
            result.putBoolean("registered",true);
            Thread.sleep(type==82 || type==Sensor.TYPE_LIGHT ? 5200 : 1800);
            result.putBoolean("flushRequested",manager.flush(this));
            Thread.sleep(800);
            result.putInt("flushes",flushes);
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
                if (scalar() && count>0) {
                    result.putDouble("minimum",min);
                    result.putDouble("maximum",max);
                }
                if (bad>0 || count<1) throw new IllegalStateException("invalid events");
                if (!scalar() && (count<20 || changed<3 || prev-first<1000000000L))
                    throw new IllegalStateException("insufficient live samples");
                if (type==Sensor.TYPE_ACCELEROMETER && (mean<7 || mean>13))
                    throw new IllegalStateException("gravity scale");
                if (type==Sensor.TYPE_MAGNETIC_FIELD && (mean<1 || mean>1000))
                    throw new IllegalStateException("magnetic scale");
                if ((type==Sensor.TYPE_LIGHT || type==82) && mean<0)
                    throw new IllegalStateException("negative lux");
                if (type==27 && (mean<0 || mean>3)) throw new IllegalStateException("orientation range");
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
