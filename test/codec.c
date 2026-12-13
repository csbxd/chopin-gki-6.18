#include <aaudio/AAudio.h>
#include <media/NdkMediaCodec.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define W 320
#define H 240
#define FRAME (W * H * 3 / 2)
static unsigned char bits[1024 * 1024];
static size_t bytes;
static int run(const char *type, int encode) {
  char name[64], mime[32];
  snprintf(name, sizeof(name), "c2.mtk.%s.%s", type,
           encode ? "encoder" : "decoder");
  snprintf(mime, sizeof(mime), "video/%s", type);
  printf("Testing %s\n", name);
  AMediaCodec *c = AMediaCodec_createCodecByName(name);
  if (!c) {
    puts("create failed");
    return 1;
  }
  AMediaFormat *fmt = AMediaFormat_new();
  AMediaFormat_setString(fmt, "mime", mime);
  AMediaFormat_setInt32(fmt, "width", W);
  AMediaFormat_setInt32(fmt, "height", H);
  AMediaFormat_setInt32(fmt, "frame-rate", 30);
  AMediaFormat_setInt32(fmt, "color-format", encode ? 21 : 0x7f420888);
  if (encode) {
    AMediaFormat_setInt32(fmt, "bitrate", 512000);
    AMediaFormat_setInt32(fmt, "i-frame-interval", 1);
  }
  int st = AMediaCodec_configure(
      c, fmt, NULL, NULL, encode ? AMEDIACODEC_CONFIGURE_FLAG_ENCODE : 0);
  AMediaFormat_delete(fmt);
  if (st) {
    printf("configure failed %d\n", st);
    AMediaCodec_delete(c);
    return 2;
  }
  st = AMediaCodec_start(c);
  if (st) {
    printf("start failed %d\n", st);
    AMediaCodec_delete(c);
    return 3;
  }
  int ok = 0;
  ssize_t idx = AMediaCodec_dequeueInputBuffer(c, 1000000);
  if (idx >= 0) {
    size_t cap = 0;
    uint8_t *buf = AMediaCodec_getInputBuffer(c, idx, &cap);
    size_t len = encode ? FRAME : bytes;
    if (!buf || cap < len) {
      printf("capacity %zu\n", cap);
      goto end;
    }
    if (encode) {
      memset(buf, 96, W * H);
      memset(buf + W * H, 128, W * H / 2);
    } else
      memcpy(buf, bits, bytes);
    st = AMediaCodec_queueInputBuffer(c, idx, 0, len, 0,
                                      AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
    if (st) {
      printf("queue error %d\n", st);
      goto end;
    }
  } else {
    printf("no input %zd\n", idx);
    goto end;
  }
  for (int i = 0; i < 24; i++) {
    AMediaCodecBufferInfo info = {0};
    idx = AMediaCodec_dequeueOutputBuffer(c, &info, 80000);
    if (idx == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
      AMediaFormat *out = AMediaCodec_getOutputFormat(c);
      int32_t w = 0, h = 0;
      AMediaFormat_getInt32(out, "width", &w);
      AMediaFormat_getInt32(out, "height", &h);
      printf("format %dx%d\n", w, h);
      AMediaFormat_delete(out);
    } else if (idx >= 0) {
      size_t cap = 0;
      uint8_t *b = AMediaCodec_getOutputBuffer(c, idx, &cap);
      if (b && info.size > 0 && info.offset >= 0 &&
          (size_t)info.offset + info.size <= cap) {
        b += info.offset;
        if (encode && bytes + info.size < sizeof(bits)) {
          memcpy(bits + bytes, b, info.size);
          bytes += info.size;
          if (!(info.flags & AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG))
            ok = 1;
        }
        if (!encode && info.size >= W * H) {
          unsigned long sum = 0;
          int count = 0;
          for (int x = 0; x < W; x++) {
            sum += b[x];
            if (b[x] >= 90 && b[x] <= 102)
              count++;
          }
          printf("decoded %d bytes, test row mean luma=%lu (%d/%d)\n",
                 info.size, sum / W, count, W);
          ok = (count == W);
        }
      }
      AMediaCodec_releaseOutputBuffer(c, idx, 0);
      if (ok || (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM))
        break;
    }
  }
end:
  AMediaCodec_stop(c);
  AMediaCodec_delete(c);
  printf("%s %s bytes=%zu\n", name, ok ? "PASS" : "FAIL", bytes);
  return !ok;
}
int main() {
  int failed = 0;
  setvbuf(stdout, NULL, _IONBF, 0);
  const char *type[] = {"avc", "hevc"};
  for (int i = 0; i < 2; i++) {
    bytes = 0;
    if (run(type[i], 1) || run(type[i], 0))
      failed = 1;
  }
  AAudioStreamBuilder *b = NULL;
  AAudioStream *s = NULL;
  int r = AAudio_createStreamBuilder(&b);
  if (!r) {
    AAudioStreamBuilder_setDirection(b, AAUDIO_DIRECTION_OUTPUT);
    AAudioStreamBuilder_setChannelCount(b, 2);
    r = AAudioStreamBuilder_openStream(b, &s);
    if (!r) {
      printf("Audio opened, output only, %d Hz %d channels state=%d, no "
             "playback\n",
             AAudioStream_getSampleRate(s), AAudioStream_getChannelCount(s),
             AAudioStream_getState(s));
      AAudioStream_close(s);
    }
    AAudioStreamBuilder_delete(b);
  }
  if (r)
    printf("Audio %s\n", AAudio_convertResultToText(r));
  return r != 0 || failed;
}
