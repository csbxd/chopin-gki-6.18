package org.chopinlab.transition;

import android.app.Instrumentation;
import android.graphics.SurfaceTexture;
import android.media.MediaCodec;
import android.media.MediaFormat;
import android.os.Bundle;
import android.os.SystemClock;
import android.view.Surface;
import java.io.BufferedInputStream;
import java.io.DataInputStream;
import java.util.ArrayDeque;

/** Adaptive HEVC playback with retained output slots and reordered pictures. */
public final class Switch extends Instrumentation {
    private static final int SEGMENT = 60;
    private static final int PERIOD = SEGMENT * 2;
    private final byte[][] frames = new byte[PERIOD][];
    private final int[] pts = new int[PERIOD];
    private final Bundle result = new Bundle();
    private Bundle options;

    @Override public void onCreate(Bundle args) {
        super.onCreate(args);
        options = args;
        start();
    }

    private static void require(boolean ok, String reason) {
        if (!ok) throw new IllegalStateException(reason);
    }

    private void load(String clip) throws Exception {
        require(clip.equals("switch") || clip.equals("b4") || clip.equals("b8"), "unknown clip");
        try (DataInputStream in = new DataInputStream(new BufferedInputStream(
                getTargetContext().getAssets().open(clip + ".hvc")))) {
            for (int i = 0; i < PERIOD; ++i) {
                pts[i] = (i / SEGMENT) * SEGMENT + in.readInt();
                int size = in.readInt();
                require(size > 0 && size <= 512 * 1024, "invalid access unit");
                frames[i] = new byte[size];
                in.readFully(frames[i]);
            }
        }
    }

    private void play(MediaCodec codec, Surface surface) throws Exception {
        int loops = Integer.parseInt(options.getString("loops", "4"));
        int hold = Integer.parseInt(options.getString("hold", "5"));
        boolean same = "1".equals(options.getString("same"));
        require(loops >= 1 && loops <= 25 && hold >= 0 && hold <= 16, "invalid parameters");
        MediaFormat format = MediaFormat.createVideoFormat("video/hevc", 960, 720);
        format.setInteger(MediaFormat.KEY_MAX_WIDTH, 1440);
        format.setInteger(MediaFormat.KEY_MAX_HEIGHT, 1080);
        format.setInteger(MediaFormat.KEY_FRAME_RATE, 30);
        format.setInteger(MediaFormat.KEY_MAX_INPUT_SIZE, 512 * 1024);
        codec.configure(format, surface, null, 0);
        codec.start();

        ArrayDeque<Integer> pending = new ArrayDeque<>();
        MediaCodec.BufferInfo info = new MediaCodec.BufferInfo();
        long begin = SystemClock.elapsedRealtime();
        int input = 0, count = 0, changes = 0;
        boolean sent = false, ended = false;
        int period = same ? SEGMENT : PERIOD;
        int total = PERIOD * loops;
        while (!ended && SystemClock.elapsedRealtime() - begin < 14000 + loops * 5000) {
            if (!sent) {
                int i = codec.dequeueInputBuffer(1500);
                if (i >= 0) {
                    if (input < total) {
                        int slot = input % period;
                        byte[] au = frames[slot];
                        codec.getInputBuffer(i).put(au);
                        long stamp = 1000000L * (input - slot + pts[slot]) / 30;
                        codec.queueInputBuffer(i, 0, au.length, stamp, 0);
                        ++input;
                    } else {
                        codec.queueInputBuffer(i, 0, 0, 1000000L * input / 30,
                                MediaCodec.BUFFER_FLAG_END_OF_STREAM);
                        sent = true;
                    }
                }
            }
            int output = codec.dequeueOutputBuffer(info, 3500);
            if (output == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED) {
                MediaFormat fmt = codec.getOutputFormat();
                int w = fmt.getInteger("crop-right", fmt.getInteger("width") - 1) + 1;
                int h = fmt.getInteger("crop-bottom", fmt.getInteger("height") - 1) + 1;
                boolean hd = count % period >= SEGMENT;
                require(count == changes * SEGMENT && w == (hd ? 1440 : 960)
                        && h == (hd ? 1080 : 720), "unexpected size at frame " + count);
                ++changes;
            } else if (output >= 0) {
                ended = (info.flags & MediaCodec.BUFFER_FLAG_END_OF_STREAM) != 0;
                if (info.size > 0) {
                    require(info.presentationTimeUs == 1000000L * count / 30,
                            "timestamp mismatch at frame " + count);
                    ++count;
                    pending.add(output);
                    if (pending.size() > hold) codec.releaseOutputBuffer(pending.remove(), false);
                } else {
                    codec.releaseOutputBuffer(output, false);
                }
            }
        }
        while (!pending.isEmpty()) codec.releaseOutputBuffer(pending.remove(), false);
        result.putInt("frames", count);
        result.putInt("changes", changes - 1);
        result.putBoolean("eos", ended);
        require(ended && sent && count == total, "incomplete decode");
        require(changes == (same ? 1 : loops * 2), "missed size change");
    }

    @Override public void onStart() {
        int code = 0;
        try {
            load(options.getString("clip", "b4"));
            SurfaceTexture texture = new SurfaceTexture(false);
            Surface surface = new Surface(texture);
            try {
                MediaCodec codec = MediaCodec.createByCodecName("c2.mtk.hevc.decoder");
                try {
                    play(codec, surface);
                } finally {
                    codec.release();
                }
            } finally {
                surface.release();
                texture.release();
            }
            code = -1;
        } catch (Exception e) {
            result.putString("error", e.toString());
        }
        finish(code, result);
    }
}
