package org.chopinlab.speakerprobe;

import android.app.Instrumentation;
import android.media.AudioAttributes;
import android.media.AudioDeviceInfo;
import android.media.AudioFormat;
import android.media.AudioManager;
import android.media.AudioTimestamp;
import android.media.AudioTrack;
import android.os.Bundle;
import android.os.SystemClock;

/** Ordinary app playback. Never record, request focus or change system volume. */
public final class Probe extends Instrumentation {
    @Override public void onCreate(Bundle args) { super.onCreate(args); start(); }

    private static void requireSpeaker(AudioTrack track) {
        AudioDeviceInfo route = track.getRoutedDevice();
        if (route == null || route.getType() != AudioDeviceInfo.TYPE_BUILTIN_SPEAKER)
            throw new IllegalStateException("no internal route");
    }

    @Override public void onStart() {
        Bundle out = new Bundle();
        AudioTrack track = null;
        int result = 0;
        try {
            int uid = android.os.Process.myUid();
            if (uid < 10000) throw new IllegalStateException("unexpected UID");
            AudioManager manager = getTargetContext().getSystemService(AudioManager.class);
            if (manager.isMusicActive()) throw new IllegalStateException("busy");
            AudioDeviceInfo speaker = null;
            for (AudioDeviceInfo dev : manager.getDevices(AudioManager.GET_DEVICES_OUTPUTS))
                if (dev.getType() == AudioDeviceInfo.TYPE_BUILTIN_SPEAKER) speaker = dev;
            int channels = AudioFormat.CHANNEL_OUT_STEREO;
            int encoding = AudioFormat.ENCODING_PCM_16BIT;
            int min = AudioTrack.getMinBufferSize(48000,channels,encoding);
            if (speaker == null || min < 0) throw new IllegalStateException("no speaker or invalid profile");
            track = new AudioTrack.Builder()
                    .setAudioAttributes(new AudioAttributes.Builder()
                            .setUsage(AudioAttributes.USAGE_MEDIA)
                            .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC).build())
                    .setAudioFormat(new AudioFormat.Builder().setEncoding(encoding)
                            .setSampleRate(48000).setChannelMask(channels).build())
                    .setTransferMode(AudioTrack.MODE_STREAM)
                    .setBufferSizeInBytes(Math.max(min,19200)).build();
            if (!track.setPreferredDevice(speaker) || track.setVolume(0.1f) != AudioTrack.SUCCESS)
                throw new IllegalStateException("cannot set route or gain");
            AudioTimestamp ts = new AudioTimestamp();
            long first = -1, last = -1, previousNs = 0;
            int valid = 0;
            short[] data = new short[960];
            long start = SystemClock.elapsedRealtime();
            track.play();
            for (int i = 0; i < 100; ++i) {
                // Prime with silence, then alternate two attenuated, ramped tones.
                if (i >= 16) {
                    requireSpeaker(track);
                    int side = i < 58 ? 0 : 1;
                    for (int j = 0; j < 480; ++j) {
                        int t = (i - 16) % 42 * 480 + j;
                        double gain = Math.min(1., Math.min(t,20159 - t) / 960.);
                        double phase = 2 * Math.PI * (side == 0 ? 600 : 900) * t / 48000;
                        data[2*j + side] = (short)(1000 * gain * Math.sin(phase));
                        data[2*j + 1-side] = 0;
                    }
                }
                if (track.write(data,0,data.length,AudioTrack.WRITE_BLOCKING) != data.length)
                    throw new IllegalStateException("short write");
                if (track.getTimestamp(ts) && ts.framePosition > last && ts.nanoTime > previousNs) {
                    if (first < 0) first = ts.framePosition;
                    last = ts.framePosition;
                    previousNs = ts.nanoTime;
                    ++valid;
                }
            }
            while (track.getPlaybackHeadPosition() < 48000 && SystemClock.elapsedRealtime() - start < 2000)
                Thread.sleep(5);
            int frames = track.getPlaybackHeadPosition();
            requireSpeaker(track);
            out.putBoolean("applicationUid",uid >= 10000);
            out.putString("route","built-in speaker");
            out.putInt("headFrames",frames);
            out.putInt("timestamps",valid);
            out.putLong("stampDelta",last - first);
            out.putLong("elapsedMs",SystemClock.elapsedRealtime() - start);
            if (frames < 48000 || valid < 2 || last - first < 24000)
                throw new IllegalStateException("insufficient progress");
            result = -1;
        } catch (Exception ex) {
            out.putString("error",ex.toString());
        } finally {
            if (track != null) track.release();
        }
        finish(result,out);
    }
}
