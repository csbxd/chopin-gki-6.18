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

/** Simultaneous Android fusion clients. Never retain sensor vectors or heading. */
public final class Fusion extends Instrumentation implements SensorEventListener2 {
    private static final int[] TYPES={9,10,11,15,20,3};
    private final Sensor[] selected=new Sensor[TYPES.length];
    private final int[] count=new int[TYPES.length], invalid=new int[TYPES.length],
            flushed=new int[TYPES.length], changes=new int[TYPES.length];
    private final long[] first=new long[TYPES.length], last=new long[TYPES.length];
    private final double[] sum=new double[TYPES.length], previous=new double[TYPES.length];
    private boolean[] registered=new boolean[TYPES.length];

    @Override public void onCreate(Bundle args) { super.onCreate(args); start(); }
    @Override public void onAccuracyChanged(Sensor s,int acc) {}
    @Override public synchronized void onFlushCompleted(Sensor sensor) {
        for (int i=0;i<TYPES.length;i++) if (selected[i]==sensor) flushed[i]++;
    }
    @Override public synchronized void onSensorChanged(SensorEvent event) {
        for (int i=0;i<TYPES.length;i++) if (event.sensor==selected[i]) {
            long age=SystemClock.elapsedRealtimeNanos()-event.timestamp;
            if (age< -20000000L || age>5000000000L || event.timestamp<=last[i]) {
                invalid[i]++;
                return;
            }
            int n=(TYPES[i]==9 || TYPES[i]==10 || TYPES[i]==3) ? 3 : 4;
            if (event.values.length<n) { invalid[i]++; return; }
            double v=0;
            for (int k=0;k<n;k++) v+=event.values[k]*(double)event.values[k];
            if (!Double.isFinite(v)) { invalid[i]++; return; }
            if (count[i]==0) first[i]=event.timestamp;
            else if (previous[i]!=v) changes[i]++;
            previous[i]=v;
            last[i]=event.timestamp;
            ++count[i];
            if (TYPES[i]!=3) sum[i]+=Math.sqrt(v);
            return;
        }
    }

    @Override public void onStart() {
        SensorManager manager=getTargetContext().getSystemService(SensorManager.class);
        Activity ui=null;
        Bundle result=new Bundle();
        int code=0;
        try {
            if (android.os.Process.myUid()<10000) throw new IllegalStateException("UID");
            ui=startActivitySync(new Intent(getTargetContext(),Monitor.class).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
            waitForIdleSync();
            for (int tick=0;tick<15 && !ui.hasWindowFocus();tick++) Thread.sleep(100);
            if (!ui.hasWindowFocus()) throw new IllegalStateException("not foreground");
            for (int i=0;i<TYPES.length;i++) {
                selected[i]=manager.getDefaultSensor(TYPES[i]);
                registered[i]=selected[i]!=null && manager.registerListener(this,selected[i],20000,0);
            }
            Thread.sleep(3200);
            result.putBoolean("flushRequested",manager.flush(this));
            Thread.sleep(800);
            manager.unregisterListener(this);
            if (!ui.hasWindowFocus()) throw new IllegalStateException("lost focus");
            boolean pass=true;
            synchronized (this) {
                for (int i=0;i<TYPES.length;i++) {
                    int t=TYPES[i];
                    String key="t"+t+"_";
                    long span=(last[i]-first[i])/1000000;
                    result.putBoolean(key+"registered",registered[i]);
                    result.putInt(key+"samples",count[i]);
                    result.putInt(key+"invalid",invalid[i]);
                    result.putInt(key+"flushes",flushed[i]);
                    result.putInt(key+"changes",changes[i]);
                    result.putLong(key+"spanMs",span);
                    double mean=sum[i]/Math.max(1,count[i]);
                    if (t!=3) result.putDouble(key+"norm",mean);
                    if (!registered[i] || count[i]<20 || span<1000 || invalid[i]!=0 || flushed[i]==0)
                        pass=false;
                    if (t==9 && (mean<7 || mean>13)) pass=false;
                    if ((t==11 || t==15 || t==20) && (mean<0.8 || mean>1.2)) pass=false;
                }
            }
            if (pass) code=-1;
        } catch (Exception ex) {
            result.putString("error",ex.toString());
        } finally {
            manager.unregisterListener(this);
            if (ui!=null) ui.finishAndRemoveTask();
        }
        finish(code,result);
    }
}
