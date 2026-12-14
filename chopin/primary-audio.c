// SPDX-License-Identifier: Apache-2.0
// Android primary HAL for MT6893 DL1/I2S3 and optional MT6359 UL1 capture.
#define LOG_TAG "ChopinPCM"
#include <errno.h>
#include <hardware/audio.h>
#include <log/log.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <tinyalsa/asoundlib.h>
#include <unistd.h>

struct primary {
    struct audio_hw_device dev;
#ifdef CHOPIN_MIC
    pthread_mutex_t lock;
    struct capture *input;
    bool muted;
#endif
};

struct playback {
    struct audio_stream_out stream;
    pthread_mutex_t lock;
    struct pcm_config config;
    struct pcm *pcm;
    audio_format_t format;
    uint64_t lifetime_frames;
    uint64_t session_frames;
    uint64_t last_position;
};

static uint32_t rate(const struct audio_stream *s)
{
    return ((const struct playback *)s)->config.rate;
}

static int set_rate(struct audio_stream *s, uint32_t n)
{
    return n == rate(s) ? 0 : -ENOSYS;
}

static audio_format_t format(const struct audio_stream *s)
{
    return ((const struct playback *)s)->format;
}

static int set_format(struct audio_stream *s, audio_format_t fmt)
{
    return fmt == format(s) ? 0 : -ENOSYS;
}

static audio_channel_mask_t channels(const struct audio_stream *s)
{
    return AUDIO_CHANNEL_OUT_STEREO;
}

static size_t frame_bytes(const struct playback *p)
{
    return p->format == AUDIO_FORMAT_PCM_32_BIT ? 8 : 4;
}

static size_t buffer_size(const struct audio_stream *s)
{
    const struct playback *p = (const struct playback *)s;
    return p->config.period_size * frame_bytes(p);
}

static uint32_t latency(const struct audio_stream_out *s)
{
    const struct playback *p = (const struct playback *)s;
    return (1000u*p->config.period_count*p->config.period_size + p->config.rate-1)/p->config.rate;
}

static int stream_dump(const struct audio_stream *s, int fd)
{
    struct playback *p = (struct playback *)s;
    pthread_mutex_lock(&p->lock);
    dprintf(fd, "Chopin I2S3 %u Hz %zu bytes/frame, active=%d total=%llu\n",
            p->config.rate,frame_bytes(p),!!p->pcm,(unsigned long long)p->lifetime_frames);
    pthread_mutex_unlock(&p->lock);
    return 0;
}

static int effect(const struct audio_stream *s, effect_handle_t handle)
{
    return -ENOSYS;
}

static int set_stream_params(struct audio_stream *s, const char *pairs)
{
    return 0;
}

static char *stream_params(const struct audio_stream *s, const char *keys)
{
    return strdup("");
}

static int soft_volume(struct audio_stream_out *s, float left, float right)
{
    // Let the framework mixer apply the user's volume curve.
    return -ENOSYS;
}

static void close_pcm(struct playback *p)
{
    if (p->pcm) {
        pcm_close(p->pcm);
        p->pcm = NULL;
        ALOGI("DL1 stopped after %llu frames",(unsigned long long)p->session_frames);
    }
    p->session_frames=0;
}

static int standby(struct audio_stream *s)
{
    struct playback *p=(struct playback *)s;
    pthread_mutex_lock(&p->lock);
    close_pcm(p);
    pthread_mutex_unlock(&p->lock);
    return 0;
}

static int presentation(const struct audio_stream_out *s, uint64_t *frames, struct timespec *when)
{
    struct playback *p=(struct playback *)s;
    int ret=-ENODATA;
    unsigned avail=0;
    pthread_mutex_lock(&p->lock);
    if (p->pcm && !pcm_get_htimestamp(p->pcm,&avail,when)) {
        unsigned capacity=pcm_get_buffer_size(p->pcm);
        if (avail<=capacity && p->session_frames>=capacity-avail) {
            uint64_t pos=p->lifetime_frames-(capacity-avail);
            if (pos>=p->last_position) {
                *frames=p->last_position=pos;
                ret=0;
            }
        }
    }
    pthread_mutex_unlock(&p->lock);
    return ret;
}

static int rendered(const struct audio_stream_out *s, uint32_t *frames)
{
    struct playback *p=(struct playback *)s;
    pthread_mutex_lock(&p->lock);
    *frames=(uint32_t)p->session_frames;
    pthread_mutex_unlock(&p->lock);
    return 0;
}

static int next_timestamp(const struct audio_stream_out *s, int64_t *time)
{
    return -ENOSYS;
}

static ssize_t write_pcm(struct audio_stream_out *s, const void *data, size_t bytes)
{
    struct playback *p=(struct playback *)s;
    if (!bytes) return 0;
    if (!data || bytes>INT32_MAX || bytes%frame_bytes(p)) return -EINVAL;
    pthread_mutex_lock(&p->lock);
    if (!p->pcm) {
        p->pcm=pcm_open(0,0,PCM_OUT|PCM_MONOTONIC,&p->config);
        if (!p->pcm || !pcm_is_ready(p->pcm)) {
            ALOGE("DL1 open: %s",p->pcm ? pcm_get_error(p->pcm) : "allocation failed");
            goto failure;
        }
        ALOGI("DL1 start %u Hz %zu bytes/frame",p->config.rate,frame_bytes(p));
    }
    if (pcm_write(p->pcm,data,(unsigned)bytes)) {
        ALOGE("DL1 write: %s",pcm_get_error(p->pcm));
        goto failure;
    }
    p->lifetime_frames+=bytes/frame_bytes(p);
    p->session_frames+=bytes/frame_bytes(p);
    pthread_mutex_unlock(&p->lock);
    return (ssize_t)bytes;
failure:
    close_pcm(p);
    pthread_mutex_unlock(&p->lock);
    usleep(10000);
    return -EIO;
}

static int open_output(struct audio_hw_device *dev, audio_io_handle_t handle,
                       audio_devices_t devices, audio_output_flags_t flags,
                       struct audio_config *cfg, struct audio_stream_out **stream,
                       const char *address)
{
    if (!stream || !cfg) return -EINVAL;
    *stream=NULL;
    if (flags&(AUDIO_OUTPUT_FLAG_COMPRESS_OFFLOAD|AUDIO_OUTPUT_FLAG_MMAP_NOIRQ))
        return -ENOSYS;
    if (!cfg->sample_rate) cfg->sample_rate=48000;
    if (cfg->channel_mask==AUDIO_CHANNEL_NONE) cfg->channel_mask=AUDIO_CHANNEL_OUT_STEREO;
    if (cfg->format==AUDIO_FORMAT_DEFAULT) cfg->format=AUDIO_FORMAT_PCM_16_BIT;
    if ((cfg->sample_rate!=48000 && cfg->sample_rate!=44100) ||
        cfg->channel_mask!=AUDIO_CHANNEL_OUT_STEREO ||
        (cfg->format!=AUDIO_FORMAT_PCM_16_BIT && cfg->format!=AUDIO_FORMAT_PCM_32_BIT)) {
        cfg->sample_rate=48000;
        cfg->channel_mask=AUDIO_CHANNEL_OUT_STEREO;
        cfg->format=AUDIO_FORMAT_PCM_16_BIT;
        return -EINVAL;
    }
    struct playback *p=calloc(1,sizeof(*p));
    if (!p) return -ENOMEM;
    int err=pthread_mutex_init(&p->lock,NULL);
    if (err) {
        free(p);
        return -err;
    }
    p->config=(struct pcm_config){
        .channels=2,.rate=cfg->sample_rate,.period_size=480,.period_count=4,
        .format=cfg->format==AUDIO_FORMAT_PCM_32_BIT ? PCM_FORMAT_S32_LE : PCM_FORMAT_S16_LE,
        .start_threshold=960,.stop_threshold=1920,
    };
    p->format=cfg->format;
    p->stream.common=(struct audio_stream){
        .get_sample_rate=rate,.set_sample_rate=set_rate,.get_buffer_size=buffer_size,
        .get_channels=channels,.get_format=format,.set_format=set_format,
        .standby=standby,.dump=stream_dump,.set_parameters=set_stream_params,
        .get_parameters=stream_params,.add_audio_effect=effect,.remove_audio_effect=effect,
    };
    p->stream.get_latency=latency;
    p->stream.set_volume=soft_volume;
    p->stream.write=write_pcm;
    p->stream.get_render_position=rendered;
    p->stream.get_next_write_timestamp=next_timestamp;
    p->stream.get_presentation_position=presentation;
    *stream=&p->stream;
    return 0;
}

static void close_output(struct audio_hw_device *dev, struct audio_stream_out *stream)
{
    if (!stream) return;
    struct playback *p=(struct playback *)stream;
    standby(&stream->common);
    pthread_mutex_destroy(&p->lock);
    free(p);
}

#ifdef CHOPIN_MIC
#include "mt6359-input.inc"
#else
static int start_input(struct audio_hw_device *dev, audio_io_handle_t handle,
                       audio_devices_t devices, struct audio_config *config,
                       struct audio_stream_in **stream, audio_input_flags_t flags,
                       const char *address, audio_source_t source)
{
    if (stream) *stream=NULL;
    return -ENODEV; // No capture DAI is wired on this speaker-only card.
}

static void close_input(struct audio_hw_device *dev, struct audio_stream_in *stream) {}
static size_t input_size(const struct audio_hw_device *dev, const struct audio_config *cfg) { return 0; }
static int mute_mic(struct audio_hw_device *dev,bool value) { return -ENOSYS; }
static int get_mute(const struct audio_hw_device *dev,bool *value) { return -ENOSYS; }
#endif
static int initialize(const struct audio_hw_device *dev) { return 0; }
static int mode(struct audio_hw_device *dev, audio_mode_t m) { return 0; }
static int volume(struct audio_hw_device *dev,float value) { return -ENOSYS; }
static int get_volume(struct audio_hw_device *dev,float *value) { return -ENOSYS; }
static int mute(struct audio_hw_device *dev,bool value) { return -ENOSYS; }
static int master_mute(struct audio_hw_device *dev,bool *value) { return -ENOSYS; }
static int params(struct audio_hw_device *dev,const char *kv) { return 0; }
static char *query(const struct audio_hw_device *dev,const char *keys) { return strdup(""); }
static int dump(const audio_hw_device_t *dev,int fd) {
#ifdef CHOPIN_MIC
    dprintf(fd,"Chopin MT6893 I2S3 primary, MT6359 UL1 capture\n");
#else
    dprintf(fd,"Chopin MT6893 I2S3 primary, playback only\n");
#endif
    return 0;
}
static int shutdown_device(hw_device_t *dev) {
#ifdef CHOPIN_MIC
    pthread_mutex_destroy(&((struct primary *)dev)->lock);
#endif
    free(dev);
    return 0;
}
static int open_device(const hw_module_t *mod,const char *name,hw_device_t **out)
{
    if (!out || strcmp(name,AUDIO_HARDWARE_INTERFACE)) return -EINVAL;
    struct primary *p=calloc(1,sizeof(*p));
    if (!p) return -ENOMEM;
#ifdef CHOPIN_MIC
    int err=pthread_mutex_init(&p->lock,NULL);
    if (err) { free(p); return -err; }
#endif
    p->dev=(struct audio_hw_device){
        .common={.tag=HARDWARE_DEVICE_TAG, .version=AUDIO_DEVICE_API_VERSION_2_0,
                 .module=(struct hw_module_t *)mod, .close=shutdown_device},
        .init_check=initialize, .set_mode=mode,
        .set_voice_volume=volume,.set_master_volume=volume,.get_master_volume=get_volume,
        .set_master_mute=mute,.get_master_mute=master_mute,
        .set_mic_mute=mute_mic,.get_mic_mute=get_mute,
        .set_parameters=params,.get_parameters=query,.get_input_buffer_size=input_size,
        .open_output_stream=open_output,.close_output_stream=close_output,
        .open_input_stream=start_input,.close_input_stream=close_input,.dump=dump,
    };
    *out=&p->dev.common;
    ALOGI("registered primary I2S3 output");
    return 0;
}
static struct hw_module_methods_t methods = { .open=open_device };
struct audio_module HAL_MODULE_INFO_SYM = {
    .common={ .tag=HARDWARE_MODULE_TAG, .module_api_version=AUDIO_MODULE_API_VERSION_0_1,
              .hal_api_version=HARDWARE_HAL_API_VERSION, .id=AUDIO_HARDWARE_MODULE_ID,
              .name="Chopin MT6893 stereo", .author="chopin-gki-6.18", .methods=&methods }
};
