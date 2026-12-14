package org.chopinlab.micprobe;

import android.app.Activity;
import android.app.Instrumentation;
import android.content.Intent;
import android.media.AudioAttributes;
import android.media.AudioDeviceInfo;
import android.media.AudioFormat;
import android.media.AudioManager;
import android.media.AudioRecord;
import android.media.AudioTrack;
import android.media.MediaRecorder;
import android.os.Bundle;
import android.os.SystemClock;
import java.util.Arrays;

/** In-memory matched tone test. No raw input or per-window levels leave the process. */
public class Probe extends Instrumentation {
    private static final int RATE=48000, BLOCK=960;
    private static final int LEFT=900, RIGHT=1350;
    @Override public void onCreate(Bundle args) { super.onCreate(args); start(); }

    private static double energy(short[] block,int hz) {
        double prev=0,last=0,alpha=2*Math.cos(2*Math.PI*hz/RATE);
        for (short s:block) {
            double v=s+alpha*prev-last;
            last=prev;
            prev=v;
        }
        return Math.max(0,prev*prev+last*last-alpha*prev*last)/(block.length*(double)block.length);
    }

    private static int ratioDb(double active,double baseline) {
        return (int)Math.round(10*Math.log10((active+0.25)/(baseline+0.25)));
    }

    private static AudioDeviceInfo find(AudioManager am,int mask,int type) {
        for (AudioDeviceInfo d:am.getDevices(mask)) if (d.getType()==type) return d;
        throw new IllegalStateException("device missing "+type);
    }

    private static void check(boolean ok,String message) {
        if (!ok) throw new IllegalStateException(message);
    }

    @Override public void onStart() {
        Activity screen=null;
        AudioRecord in=null;
        AudioTrack output=null;
        short[] block=new short[BLOCK];
        Bundle report=new Bundle();
        int code=0;
        try {
            check(android.os.Process.myUid()>=10000,"unexpected UID");
            Intent intent=new Intent(getTargetContext(),Monitor.class);
            screen=startActivitySync(intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
            waitForIdleSync();
            Thread.sleep(350);
            check(screen.hasWindowFocus(),"activity not foreground");
            AudioManager am=getTargetContext().getSystemService(AudioManager.class);
            check(!am.isMicrophoneMute(),"mic muted");
            check(!am.isMusicActive() && am.getMode()==AudioManager.MODE_NORMAL,"audio busy");
            check(am.getActiveRecordingConfigurations().isEmpty(),"other recording active");
            AudioDeviceInfo mic=find(am,AudioManager.GET_DEVICES_INPUTS,AudioDeviceInfo.TYPE_BUILTIN_MIC);
            AudioDeviceInfo speaker=find(am,AudioManager.GET_DEVICES_OUTPUTS,AudioDeviceInfo.TYPE_BUILTIN_SPEAKER);
            int index=am.getStreamVolume(AudioManager.STREAM_MUSIC);
            float attenuation=am.getStreamVolumeDb(AudioManager.STREAM_MUSIC,index,
                    AudioDeviceInfo.TYPE_BUILTIN_SPEAKER);
            check(!am.isStreamMute(AudioManager.STREAM_MUSIC) && index>0 &&
                    Float.isFinite(attenuation),"speaker muted");
            // Keep the peak after the framework curve at or below -34 dBFS.
            double peak=Math.min(0.50,Math.pow(10,(-34-attenuation)/20.));
            report.putInt("streamGainDb",Math.round(attenuation));
            report.putInt("testPeakDbfs",Math.round(attenuation+(float)(20*Math.log10(peak))));
            int encoding=AudioFormat.ENCODING_PCM_16BIT;
            int mono=AudioFormat.CHANNEL_IN_MONO;
            int minimum=AudioRecord.getMinBufferSize(RATE,mono,encoding);
            check(minimum>0,"input min buffer "+minimum);
            in=new AudioRecord.Builder().setAudioSource(MediaRecorder.AudioSource.MIC)
                    .setAudioFormat(new AudioFormat.Builder().setSampleRate(RATE)
                            .setChannelMask(mono).setEncoding(encoding).build())
                    .setBufferSizeInBytes(Math.max(19200,minimum)).build();
            check(in.setPreferredDevice(mic),"mic selection");
            short[] tones=new short[2*RATE];
            for (int side=0;side<2;side++) {
                for (int i=0;i<10560;i++) {
                    double ramp=Math.min(1.,Math.min(i,10559-i)/960.);
                    double phase=2*Math.PI*(side==0?LEFT:RIGHT)*i/RATE;
                    tones[2*(i+(side==0?9600:27840))+side]=(short)(32767*peak*ramp*Math.sin(phase));
                }
            }
            output=new AudioTrack.Builder().setAudioAttributes(new AudioAttributes.Builder()
                    .setUsage(AudioAttributes.USAGE_MEDIA).setContentType(AudioAttributes.CONTENT_TYPE_MUSIC).build())
                    .setAudioFormat(new AudioFormat.Builder().setSampleRate(RATE)
                            .setChannelMask(AudioFormat.CHANNEL_OUT_STEREO).setEncoding(encoding).build())
                    .setTransferMode(AudioTrack.MODE_STATIC).setBufferSizeInBytes(tones.length*2).build();
            check(output.setPreferredDevice(speaker) && output.setVolume(1.0f)==AudioTrack.SUCCESS,
                    "speaker selection");
            check(output.write(tones,0,tones.length)==tones.length,"tone buffer");
            in.startRecording();
            check(in.getRecordingState()==AudioRecord.RECORDSTATE_RECORDING,"capture unavailable");
            long start=SystemClock.elapsedRealtime();
            double quietL=0,quietR=0,left=0,leftCross=0,right=0,rightCross=0;
            int nonzero=0,clipped=0;
            double level=0, settled=0;
            for (int i=0;i<80;i++) {
                if (i==10) output.play();
                check(in.read(block,0,BLOCK,AudioRecord.READ_BLOCKING)==BLOCK,"short mic read");
                check(screen.hasWindowFocus() && !am.isMicrophoneMute(),"lost focus or muted");
                if (i>=3) check(in.getRoutedDevice()!=null &&
                        in.getRoutedDevice().getType()==AudioDeviceInfo.TYPE_BUILTIN_MIC,"wrong mic route");
                if (i>=13 && i<=54) check(output.getRoutedDevice()!=null &&
                        output.getRoutedDevice().getType()==AudioDeviceInfo.TYPE_BUILTIN_SPEAKER,"wrong output route");
                double l=energy(block,LEFT), r=energy(block,RIGHT);
                for (short s:block) {
                    if (s!=0) nonzero++;
                    level+=s*(double)s;
                    if (i>=8) settled+=s*(double)s;
                    if (s==Short.MAX_VALUE || s==Short.MIN_VALUE) clipped++;
                }
                Arrays.fill(block,(short)0);
                if (i>=8 && i<18) { quietL+=l; quietR+=r; }
                if (i>=22 && i<34) { left+=l; leftCross+=r; }
                if (i>=41 && i<53) { right+=r; rightCross+=l; }
                check(SystemClock.elapsedRealtime()-start<3500,"slow input");
            }
            in.stop();
            int a=ratioDb(left/12,quietL/10), b=ratioDb(right/12,quietR/10);
            int c=ratioDb(left/12,rightCross/12), d=ratioDb(right/12,leftCross/12);
            report.putBoolean("ordinaryApp",true);
            report.putInt("capturedFrames",80*BLOCK);
            report.putLong("elapsedMs",SystemClock.elapsedRealtime()-start);
            report.putInt("nonzero",nonzero);
            report.putInt("clipped",clipped);
            report.putInt("rmsDbfs",(int)Math.round(10*Math.log10((1+level)/(80.*BLOCK*32768*32768))));
            report.putInt("settledDbfs",(int)Math.round(10*Math.log10((1+settled)/(72.*BLOCK*32768*32768))));
            report.putInt("leftAboveQuietDb",a);
            report.putInt("rightAboveQuietDb",b);
            report.putInt("leftAboveOtherWindowDb",c);
            report.putInt("rightAboveOtherWindowDb",d);
            check(nonzero>RATE/2 && clipped<80,"empty or saturated input");
            check(Math.min(Math.min(a,b),Math.min(c,d))>=8,"insufficient tone separation");
            code=-1;
        } catch (Exception ex) {
            report.putString("error",ex.toString());
        } finally {
            Arrays.fill(block,(short)0);
            if (in!=null) in.release();
            if (output!=null) output.release();
            if (screen!=null) screen.finishAndRemoveTask();
        }
        finish(code,report);
    }
}
