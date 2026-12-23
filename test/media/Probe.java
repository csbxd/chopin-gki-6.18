package org.chopinlab.mediaprobe;

import android.app.Instrumentation;
import android.content.Intent;
import android.content.res.AssetFileDescriptor;
import android.graphics.Bitmap;
import android.media.MediaCodec;
import android.media.MediaCodecInfo;
import android.media.MediaCodecList;
import android.media.MediaExtractor;
import android.media.MediaFormat;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.view.PixelCopy;
import android.view.Surface;
import java.nio.ByteBuffer;
import java.util.Arrays;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicInteger;

/** Default Android decoding, optional explicit software control. No audio output. */
public final class Probe extends Instrumentation {
    private final Bundle result=new Bundle();
    private String selected,mode;
    private int rotation,scale,loops;
    private boolean landscape,showOnLock,switchLayout,stall;
    private final Handler handler=new Handler(Looper.getMainLooper());
    private Preview host;

    @Override public void onCreate(Bundle args) {
        super.onCreate(args);
        selected=args.getString("track","all");
        mode=args.getString("mode","default");
        rotation=Integer.parseInt(args.getString("rotation","0"));
        scale=Integer.parseInt(args.getString("scale","100"));
        loops=Integer.parseInt(args.getString("loops","1"));
        switchLayout="1".equals(args.getString("switchLayout"));
        landscape="1".equals(args.getString("landscape"));
        showOnLock="1".equals(args.getString("showOnLock"));
        check(rotation>=0 && rotation<360 && rotation%90==0, "rotation");
        check(scale>=10 && scale<=100 && loops>=1 && loops<=30, "playback arguments");
        stall="1".equals(args.getString("stall"));
        check(!stall || (selected.equals("hevc") || selected.equals("avc")), "stall track");
        start();
    }

    private static void check(boolean ok,String reason) {
        if (!ok) throw new IllegalStateException(reason);
    }

    // Keep PixelCopy setup, synchronization and hashing off the frame delivery path.
    private CompletableFuture<Integer> sampleSurface() {
        CompletableFuture<Integer> sample=new CompletableFuture<>();
        handler.post(()->{
            Bitmap bitmap=Bitmap.createBitmap(96,54,Bitmap.Config.ARGB_8888);
            try {
                PixelCopy.request(host.panel,bitmap,status->{
                    try {
                        check(status==PixelCopy.SUCCESS,"surface readback "+status);
                        sample.complete(patternHash(bitmap));
                    } catch (RuntimeException ex) {
                        sample.completeExceptionally(ex);
                    } finally {
                        bitmap.recycle();
                    }
                },handler);
            } catch (RuntimeException ex) {
                bitmap.recycle();
                sample.completeExceptionally(ex);
            }
        });
        return sample;
    }

    private static int patternHash(Bitmap b) {
        int[] pixels=new int[96*54];
        b.getPixels(pixels,0,96,0,0,96,54);
        int colorful=0;
        for (int rgb:pixels) {
            int r=(rgb>>16)&255,g=(rgb>>8)&255,blue=rgb&255;
            if (Math.max(r,Math.max(g,blue))-Math.min(r,Math.min(g,blue))>55) ++colorful;
        }
        check(colorful>700,"insufficient color in test pattern");
        return Arrays.hashCode(pixels);
    }

    private MediaCodec create(String mime) throws Exception {
        if (mode.equals("default")) return MediaCodec.createDecoderByType(mime);
        check(mode.equals("software"),"mode");
        for (MediaCodecInfo info:new MediaCodecList(MediaCodecList.REGULAR_CODECS).getCodecInfos()) {
            if (!info.isEncoder() && info.isSoftwareOnly() && Arrays.asList(info.getSupportedTypes()).contains(mime))
                return MediaCodec.createByCodecName(info.getName());
        }
        throw new IllegalStateException("no software control");
    }

    private boolean runTrack(String label,String file,String mime) {
        boolean video=mime.startsWith("video/");
        MediaExtractor src=new MediaExtractor();
        MediaCodec codec=null;
        String key=label+"_";
        try (AssetFileDescriptor afd=getTargetContext().getAssets().openFd(file)) {
            src.setDataSource(afd.getFileDescriptor(),afd.getStartOffset(),afd.getLength());
            int index=0;
            while (index<src.getTrackCount() && !mime.equals(src.getTrackFormat(index).getString(MediaFormat.KEY_MIME)))
                index++;
            check(index<src.getTrackCount(),"missing track");
            src.selectTrack(index);
            MediaFormat format=src.getTrackFormat(index);
            if (video) format.setInteger(MediaFormat.KEY_ROTATION,rotation);
            codec=create(mime);
            result.putString(key+"codec",codec.getName());
            result.putBoolean(key+"hardware",codec.getCodecInfo().isHardwareAccelerated());
            Surface surface=video?host.panel.getHolder().getSurface():null;
            codec.configure(format,surface,null,0);
            AtomicInteger rendered=new AtomicInteger();
            if (video) codec.setOnFrameRenderedListener((mc,pts,ns)->rendered.incrementAndGet(),handler);
            codec.start();
            if (stall) {
                check(codec.getCodecInfo().isHardwareAccelerated(), "hardware decoder required");
                SlowConsumer.run(src,codec,result,key);
                return true;
            }
            boolean sent=false,ended=false;
            int repeats=0;
            int count=video?loops:1;
            int expected=(label.equals("hd60")?720:60)*count;
            long durationUs=format.containsKey(MediaFormat.KEY_DURATION)
                    ?format.getLong(MediaFormat.KEY_DURATION):2000000L;
            long offset=0;
            long t0=SystemClock.elapsedRealtime(),last=-1,startNs=-1;
            int frames=0,bytes=0,nonzero=0,late=0;
            CompletableFuture<Integer> first=null;
            MediaCodec.BufferInfo meta=new MediaCodec.BufferInfo();
            while (!ended && SystemClock.elapsedRealtime()-t0<durationUs*count/1000+8500) {
                if (!sent) {
                    int i=codec.dequeueInputBuffer(2500);
                    if (i>=0) {
                        ByteBuffer buf=codec.getInputBuffer(i);
                        buf.clear();
                        int size=src.readSampleData(buf,0);
                        if (size<0 && ++repeats<count) {
                            src.seekTo(0,MediaExtractor.SEEK_TO_CLOSEST_SYNC);
                            offset+=durationUs;
                            buf.clear();
                            size=src.readSampleData(buf,0);
                        }
                        if (size<0) {
                            codec.queueInputBuffer(i,0,0,0,MediaCodec.BUFFER_FLAG_END_OF_STREAM);
                            sent=true;
                        } else {
                            codec.queueInputBuffer(i,0,size,offset+src.getSampleTime(),0);
                            src.advance();
                        }
                    }
                }
                int i=codec.dequeueOutputBuffer(meta,4500);
                if (i<0) continue;
                ended=(meta.flags & MediaCodec.BUFFER_FLAG_END_OF_STREAM)!=0;
                boolean payload=meta.size>0 && (meta.flags & MediaCodec.BUFFER_FLAG_CODEC_CONFIG)==0;
                if (!payload) { codec.releaseOutputBuffer(i,false); continue; }
                check(meta.presentationTimeUs>=last,"reversed timestamp");
                last=meta.presentationTimeUs;
                ++frames;
                if (video) {
                    if (startNs<0) startNs=System.nanoTime()-last*1000;
                    long due=startNs+last*1000;
                    long delta=due-System.nanoTime();
                    if (delta>12000000L) Thread.sleep((delta-9000000L)/1000000L);
                    if (delta< -50000000L) late++;
                    codec.releaseOutputBuffer(i,due);
                    if (frames==15) first=sampleSurface();
                    if (switchLayout && frames%180==90 && frames<expected-30) {
                        int step=frames/180;
                        runOnMainSync(()->host.switchLayout(step));
                        result.putInt(key+"switches",step+1);
                    }
                } else {
                    ByteBuffer pcm=codec.getOutputBuffer(i);
                    bytes+=pcm.remaining();
                    while (pcm.hasRemaining()) if (pcm.get()!=0) nonzero++;
                    codec.releaseOutputBuffer(i,false);
                }
            }
            result.putInt(key+"buffers",frames);
            result.putInt(key+"loops",count);
            result.putLong(key+"elapsedMs",SystemClock.elapsedRealtime()-t0);
            if (video) {
                Thread.sleep(150);
                check(first!=null,"no initial frame sample");
                int initial=first.get(1200,TimeUnit.MILLISECONDS);
                boolean changed=initial!=sampleSurface().get(1200,TimeUnit.MILLISECONDS);
                result.putBoolean(key+"changed",changed);
                result.putInt(key+"rendered",rendered.get());
                result.putInt(key+"late",late);
                check(ended && frames==expected && last>1900000 && changed
                        && rendered.get()*6>=expected*5,"missing frames");
            } else {
                result.putInt(key+"bytes",bytes);
                check(ended && last>1900000 && bytes>=360000 && nonzero>bytes/4,"invalid PCM");
            }
            result.putBoolean(key+"complete",true);
            return true;
        } catch (Exception ex) {
            result.putString(key+"error",ex.toString());
            return false;
        } finally {
            if (codec!=null) codec.release();
            src.release();
        }
    }

    @Override public void onStart() {
        int code=0;
        try {
            check(android.os.Process.myUid()>=10000,"app UID");
            host=(Preview)startActivitySync(new Intent(getTargetContext(),Preview.class)
                    .putExtra("scale",scale).putExtra("landscape",landscape)
                    .putExtra("showOnLock",showOnLock).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
            waitForIdleSync();
            for (int i=0;i<25 && (!host.hasWindowFocus() ||
                    !host.panel.getHolder().getSurface().isValid());i++) Thread.sleep(100);
            check(host.hasWindowFocus() && host.panel.getHolder().getSurface().isValid(),"foreground surface");
            result.putString("mode",mode);
            int n=0;
            boolean ok=true;
            if (selected.equals("all") || selected.contains("avc")) {
                n++;
                ok&=runTrack("avc","avc.mp4",MediaFormat.MIMETYPE_VIDEO_AVC);
            }
            if (selected.equals("hevc")) {
                n++;
                ok&=runTrack("hevc","hevc.mp4",MediaFormat.MIMETYPE_VIDEO_HEVC);
            }
            if (selected.equals("hd60")) {
                n++;
                ok&=runTrack("hd60","hd60.mp4",MediaFormat.MIMETYPE_VIDEO_AVC);
            }
            if (selected.equals("all") || selected.contains("vp9")) {
                n++;
                ok&=runTrack("vp9","vp9.webm",MediaFormat.MIMETYPE_VIDEO_VP9);
            }
            if (selected.equals("all") || selected.contains("aac")) {
                n++;
                ok&=runTrack("aac","avc.mp4",MediaFormat.MIMETYPE_AUDIO_AAC);
            }
            if (ok && n>0) code=-1;
        } catch (Exception ex) {
            result.putString("error",ex.toString());
        } finally {
            if (host!=null) host.finishAndRemoveTask();
        }
        finish(code,result);
    }
}
