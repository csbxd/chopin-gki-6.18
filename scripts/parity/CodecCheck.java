// SPDX-License-Identifier: GPL-2.0-only
import android.media.MediaCodec;
import android.media.MediaCodecInfo;
import android.media.MediaFormat;
import android.media.Image;
import android.os.SystemClock;
import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.Arrays;

// In-memory synthetic frames only. No camera, microphone, files or surfaces.
public class CodecCheck {
    static final int W=320, H=240, N=12, Y=W*H;
    static int luma(int frame) { return (frame % 2 == 0) ? 48 : 192; }
    public static void main(String[] args) throws Exception {
        ArrayList<byte[]> packets = new ArrayList<>();
        MediaFormat fmt=MediaFormat.createVideoFormat("video/avc",W,H);
        fmt.setInteger(MediaFormat.KEY_COLOR_FORMAT,MediaCodecInfo.CodecCapabilities.COLOR_FormatYUV420Flexible);
        fmt.setInteger(MediaFormat.KEY_BIT_RATE, 800000);
        fmt.setInteger(MediaFormat.KEY_FRAME_RATE, 25);
        fmt.setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 1);
        MediaFormat encoded=null;
        for(int stage=0;stage<2;stage++) {
            boolean enc=stage==0;
            String name="c2.mtk.avc."+(enc?"encoder":"decoder");
            MediaCodec codec=MediaCodec.createByCodecName(name);
            int in=0, out=0, matched=0;
            try {
                if (!enc) {
                    if (encoded==null || packets.size()!=N) throw new AssertionError("missing encoded stream");
                    fmt=MediaFormat.createVideoFormat("video/avc",W,H);
                    for(String k:new String[]{"csd-0","csd-1"}) if(encoded.containsKey(k))
                        fmt.setByteBuffer(k,encoded.getByteBuffer(k).duplicate());
                    fmt.setInteger(MediaFormat.KEY_COLOR_FORMAT,MediaCodecInfo.CodecCapabilities.COLOR_FormatYUV420Flexible);
                }
                System.out.println("configure "+codec.getName());
                codec.configure(fmt,null,null,enc?MediaCodec.CONFIGURE_FLAG_ENCODE:0);
                codec.start();
                long until=SystemClock.elapsedRealtime()+15000;
                MediaCodec.BufferInfo info=new MediaCodec.BufferInfo();
                boolean eos=false;
                while (!eos && SystemClock.elapsedRealtime()<until) {
                    if(in<=N){
                        int id=codec.dequeueInputBuffer(10000);
                        if(id>=0){
                            ByteBuffer input=codec.getInputBuffer(id);
                            input.clear();
                            if(in<N){
                                if(enc){
                                    byte[] frame=new byte[Y*3/2];
                                    Arrays.fill(frame,0,Y,(byte)luma(in));
                                    Arrays.fill(frame,Y,frame.length,(byte)128);
                                    input.put(frame);
                                } else input.put(packets.get(in));
                            }
                            codec.queueInputBuffer(id,0,input.position(),132+40000L*in,
                                    in==N?MediaCodec.BUFFER_FLAG_END_OF_STREAM:0);
                            in++;
                        }
                    }
                    int id=codec.dequeueOutputBuffer(info,10000);
                    if(id==MediaCodec.INFO_OUTPUT_FORMAT_CHANGED && enc) encoded=codec.getOutputFormat();
                    if(id<0) continue;
                    if((info.flags & MediaCodec.BUFFER_FLAG_CODEC_CONFIG)==0 && info.size>0){
                        if(enc) {
                            ByteBuffer data=codec.getOutputBuffer(id);
                            byte[] bytes=new byte[info.size];data.get(bytes);packets.add(bytes);
                        } else {
                            try (Image image=codec.getOutputImage(id)) {
                                if(image==null)throw new AssertionError("missing YUV output");
                                Image.Plane y=image.getPlanes()[0];
                                int level=Byte.toUnsignedInt(y.getBuffer().get(H/2*y.getRowStride()+W/2*y.getPixelStride()));
                                if(Math.abs(level-luma(out))<16)matched++;
                            }
                        }
                        out++;
                    }
                    eos=(info.flags & MediaCodec.BUFFER_FLAG_END_OF_STREAM)!=0;
                    codec.releaseOutputBuffer(id,false);
                }
                System.out.println(name+" out="+out+" eos="+eos+" lumaMatches="+matched);
                if(!eos || out!=N || (!enc && matched!=N)) throw new AssertionError("frame verification");
                codec.stop();
            } finally { codec.release(); }
        }
        System.out.println("PASS MTK AVC roundtrip");
    }
}
