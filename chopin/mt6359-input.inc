// SPDX-License-Identifier: Apache-2.0
// MT6359 main AMIC. One capture path owned by Android's primary mixer.
struct capture {
    struct audio_stream_in stream;
    struct primary *device;
    struct pcm *pcm;
    uint64_t frames;
    uint64_t lost;
};

static uint32_t in_rate(const struct audio_stream *s) { return 48000; }
static audio_format_t in_format(const struct audio_stream *s) { return AUDIO_FORMAT_PCM_16_BIT; }
static int in_set_rate(struct audio_stream *s,uint32_t n) { return n==48000 ? 0 : -ENOSYS; }
static int in_set_format(struct audio_stream *s,audio_format_t f) {
    return f==AUDIO_FORMAT_PCM_16_BIT ? 0 : -ENOSYS;
}
static audio_channel_mask_t in_channels(const struct audio_stream *s) { return AUDIO_CHANNEL_IN_MONO; }
static size_t in_buffer(const struct audio_stream *s) { return 960; }
static size_t input_size(const struct audio_hw_device *dev,const struct audio_config *cfg) {
    return cfg && cfg->sample_rate==48000 && cfg->format==AUDIO_FORMAT_PCM_16_BIT &&
           cfg->channel_mask==AUDIO_CHANNEL_IN_MONO ? 960 : 0;
}

static int setup_main_mic(void)
{
    static const struct { const char *name; const char *value; int index; } route[] = {
        {"PGA_L_Mux","AIN0",0},
        {"ADC_L_Mux","Left Preamplifier",0},
        {"MISO0_MUX","UL1_CH1",0},
        {"MISO1_MUX","UL1_CH1",0},
        {"UL_SRC_MUX","AMIC",0},
        {"PGA1 Volume",NULL,2},
        {"UL1_CH1 ADDA_UL_CH1",NULL,1},
    };
    struct mixer *mx=mixer_open(0);
    if (!mx) return -ENODEV;
    int status=0;
    for (unsigned i=0;i<sizeof(route)/sizeof(route[0]);i++) {
        struct mixer_ctl *ctl=mixer_get_ctl_by_name(mx,route[i].name);
        if (!ctl) status=-ENOENT;
        else if (route[i].value) status=mixer_ctl_set_enum_by_string(ctl,route[i].value);
        else status=mixer_ctl_set_value(ctl,0,route[i].index);
        if (status<0) {
            ALOGE("UL1 route %s failed %d",route[i].name,status);
            break;
        }
    }
    mixer_close(mx);
    return status<0 ? status : 0;
}

static void drop_capture(struct capture *in)
{
    if (in && in->pcm) {
        pcm_close(in->pcm);
        in->pcm=NULL;
        ALOGI("UL1 standby after %llu frames",(unsigned long long)in->frames);
    }
}

static int mute_mic(struct audio_hw_device *dev,bool muted)
{
    struct primary *d=(struct primary *)dev;
    pthread_mutex_lock(&d->lock);
    d->muted=muted;
    if (muted) drop_capture(d->input);
    pthread_mutex_unlock(&d->lock);
    return 0;
}

static int get_mute(const struct audio_hw_device *dev,bool *value)
{
    struct primary *d=(struct primary *)dev;
    if (!value) return -EINVAL;
    pthread_mutex_lock(&d->lock);
    *value=d->muted;
    pthread_mutex_unlock(&d->lock);
    return 0;
}

static int in_standby(struct audio_stream *stream)
{
    struct capture *in=(struct capture *)stream;
    pthread_mutex_lock(&in->device->lock);
    drop_capture(in);
    pthread_mutex_unlock(&in->device->lock);
    return 0;
}

static int in_dump(const struct audio_stream *s,int fd)
{
    struct capture *in=(struct capture *)s;
    pthread_mutex_lock(&in->device->lock);
    dprintf(fd,"Chopin UL1 48000 Hz mono active=%d muted=%d frames=%llu\n",!!in->pcm,
            in->device->muted,(unsigned long long)in->frames);
    pthread_mutex_unlock(&in->device->lock);
    return 0;
}

static int in_gain(struct audio_stream_in *s,float gain) { return -ENOSYS; }
static uint32_t in_lost(struct audio_stream_in *stream)
{
    struct capture *in=(struct capture *)stream;
    pthread_mutex_lock(&in->device->lock);
    uint32_t lost=(uint32_t)in->lost;
    in->lost=0;
    pthread_mutex_unlock(&in->device->lock);
    return lost;
}

static int in_position(const struct audio_stream_in *s,int64_t *frames,int64_t *ns)
{
    struct capture *in=(struct capture *)s;
    struct timespec ts;
    unsigned avail=0;
    if (!frames || !ns) return -EINVAL;
    pthread_mutex_lock(&in->device->lock);
    int ret=-ENODATA;
    if (in->pcm && !pcm_get_htimestamp(in->pcm,&avail,&ts) &&
        avail<=pcm_get_buffer_size(in->pcm)) {
        *frames=(int64_t)(in->frames+avail);
        *ns=(int64_t)ts.tv_sec*1000000000LL+ts.tv_nsec;
        ret=0;
    }
    pthread_mutex_unlock(&in->device->lock);
    return ret;
}

static ssize_t read_input(struct audio_stream_in *stream,void *data,size_t bytes)
{
    struct capture *in=(struct capture *)stream;
    struct primary *d=in->device;
    if (!bytes) return 0;
    if (!data || (bytes & 1) || bytes>65536) return -EINVAL;
    pthread_mutex_lock(&d->lock);
    if (d->muted) {
        /* Do not open the ALSA device when Android has muted the mic. */
        memset(data,0,bytes);
        pthread_mutex_unlock(&d->lock);
        usleep((useconds_t)((uint64_t)bytes * 1000000 / 96000));
        return (ssize_t)bytes;
    }
    if (!in->pcm) {
        struct pcm_config cfg = {
            .channels=1,.rate=48000,.period_size=480,.period_count=4,
            .format=PCM_FORMAT_S16_LE,.start_threshold=1,.stop_threshold=1920,
        };
        if (setup_main_mic()) goto failure;
        in->pcm=pcm_open(0,1,PCM_IN|PCM_MONOTONIC,&cfg);
        if (!in->pcm || !pcm_is_ready(in->pcm)) {
            ALOGE("UL1 open: %s",in->pcm ? pcm_get_error(in->pcm) : "allocation failed");
            goto failure;
        }
        ALOGI("UL1 start 48000 Hz mono");
    }
    if (pcm_read(in->pcm,data,(unsigned)bytes)) {
        ALOGE("UL1 read: %s",pcm_get_error(in->pcm));
        goto failure;
    }
    in->frames+=bytes/2;
    pthread_mutex_unlock(&d->lock);
    return (ssize_t)bytes;
failure:
    memset(data,0,bytes);
    drop_capture(in);
    in->lost+=bytes/2;
    pthread_mutex_unlock(&d->lock);
    usleep(10000);
    return -EIO;
}

static int start_input(struct audio_hw_device *dev, audio_io_handle_t handle,
                       audio_devices_t devices, struct audio_config *cfg,
                       struct audio_stream_in **stream, audio_input_flags_t flags,
                       const char *address, audio_source_t source)
{
    struct primary *d=(struct primary *)dev;
    if (!cfg || !stream) return -EINVAL;
    *stream=NULL;
    if ((devices!=AUDIO_DEVICE_IN_BUILTIN_MIC && devices!=AUDIO_DEVICE_NONE) ||
        (flags & (AUDIO_INPUT_FLAG_MMAP_NOIRQ|AUDIO_INPUT_FLAG_HW_HOTWORD)) ||
        source==AUDIO_SOURCE_VOICE_CALL || source==AUDIO_SOURCE_VOICE_UPLINK ||
        source==AUDIO_SOURCE_VOICE_DOWNLINK || source==AUDIO_SOURCE_REMOTE_SUBMIX)
        return -ENODEV;
    if (!cfg->sample_rate) cfg->sample_rate=48000;
    if (cfg->channel_mask==AUDIO_CHANNEL_NONE) cfg->channel_mask=AUDIO_CHANNEL_IN_MONO;
    if (cfg->format==AUDIO_FORMAT_DEFAULT) cfg->format=AUDIO_FORMAT_PCM_16_BIT;
    if (!input_size(dev,cfg)) {
        cfg->sample_rate=48000;
        cfg->format=AUDIO_FORMAT_PCM_16_BIT;
        cfg->channel_mask=AUDIO_CHANNEL_IN_MONO;
        return -EINVAL;
    }
    struct capture *in=calloc(1,sizeof(*in));
    if (!in) return -ENOMEM;
    in->device=d;
    in->stream.common=(struct audio_stream){
        .get_sample_rate=in_rate,.set_sample_rate=in_set_rate,.get_buffer_size=in_buffer,
        .get_channels=in_channels,.get_format=in_format,.set_format=in_set_format,
        .standby=in_standby,.dump=in_dump,.set_parameters=set_stream_params,
        .get_parameters=stream_params,.add_audio_effect=effect,.remove_audio_effect=effect,
    };
    in->stream.set_gain=in_gain;
    in->stream.read=read_input;
    in->stream.get_input_frames_lost=in_lost;
    in->stream.get_capture_position=in_position;
    pthread_mutex_lock(&d->lock);
    if (d->input) {
        pthread_mutex_unlock(&d->lock);
        free(in);
        return -EBUSY;
    }
    d->input=in;
    *stream=&in->stream;
    pthread_mutex_unlock(&d->lock);
    return 0;
}

static void close_input(struct audio_hw_device *dev,struct audio_stream_in *stream)
{
    struct primary *d=(struct primary *)dev;
    struct capture *in=(struct capture *)stream;
    if (!in) return;
    pthread_mutex_lock(&d->lock);
    drop_capture(in);
    d->input=NULL;
    pthread_mutex_unlock(&d->lock);
    free(in);
}
