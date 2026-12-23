package org.chopinlab.mediaprobe;

import android.media.MediaCodec;
import android.media.MediaExtractor;
import android.os.Bundle;
import android.os.SystemClock;
import java.nio.ByteBuffer;
import java.util.ArrayDeque;

/** Retain Surface output like a paused player, then release and drain through EOS. */
final class SlowConsumer {
    private SlowConsumer() {}

    static void run(MediaExtractor source, MediaCodec codec, Bundle result, String key)
            throws Exception {
        final ArrayDeque<Integer> held = new ArrayDeque<>();
        MediaCodec.BufferInfo info = new MediaCodec.BufferInfo();
        long start = SystemClock.elapsedRealtime();
        long lastInput = start;
        int submitted = 0, received = 0, repeats = 0;
        boolean withholding = true, sentEos = false, ended = false;
        while (!ended && SystemClock.elapsedRealtime() - start < 15000) {
            if (!sentEos) {
                int input = codec.dequeueInputBuffer(2500);
                if (input >= 0) {
                    ByteBuffer block = codec.getInputBuffer(input);
                    block.clear();
                    int size = source.readSampleData(block, 0);
                    // Both video fixtures contain 60 frames in two seconds.
                    if (size < 0 && ++repeats < 3) {
                        source.seekTo(0, MediaExtractor.SEEK_TO_CLOSEST_SYNC);
                        block.clear();
                        size = source.readSampleData(block, 0);
                    }
                    if (size < 0) {
                        codec.queueInputBuffer(input, 0, 0, 0, MediaCodec.BUFFER_FLAG_END_OF_STREAM);
                        sentEos = true;
                    } else {
                        codec.queueInputBuffer(input, 0, size,
                                repeats * 2000000L + source.getSampleTime(), 0);
                        source.advance();
                        submitted++;
                        lastInput = SystemClock.elapsedRealtime();
                    }
                }
            }
            int output = codec.dequeueOutputBuffer(info, 4000);
            if (output >= 0) {
                ended = (info.flags & MediaCodec.BUFFER_FLAG_END_OF_STREAM) != 0;
                if (info.size > 0) received++;
                if (withholding && info.size > 0) {
                    held.add(output);
                    // Fail before a broken implementation can exhaust device memory.
                    if (held.size() >= 64) throw new IllegalStateException("no output backpressure");
                } else {
                    codec.releaseOutputBuffer(output, false);
                }
            }
            long idle = SystemClock.elapsedRealtime() - lastInput;
            if (withholding && !held.isEmpty() && !sentEos && idle >= 1000) {
                result.putInt(key + "held", held.size());
                result.putLong(key + "blocked_ms", idle);
                withholding = false;
                // The first release after >500 ms used to enqueue a worklet-less dummy.
                while (!held.isEmpty()) codec.releaseOutputBuffer(held.remove(), false);
            }
        }
        result.putInt(key + "submitted", submitted);
        result.putInt(key + "buffers", received);
        if (withholding || !sentEos || !ended || received != 180 || received != submitted) {
            throw new IllegalStateException("incomplete decode after stall");
        }
        result.putBoolean(key + "complete", true);
    }
}
