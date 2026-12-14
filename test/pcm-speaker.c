// SPDX-License-Identifier: MIT
// At most one second on the verified dedicated AFE playback PCM. No microphone.
#include <tinyalsa/asoundlib.h>
#include <inttypes.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static uint64_t millis(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC,&t);
    return (uint64_t)t.tv_sec*1000+t.tv_nsec/1000000;
}

int main(int argc,char **argv)
{
    if (argc>2 || (argc==2 && strcmp(argv[1],"--quiet-tone"))) return 2;
    FILE *f=fopen("/proc/asound/card0/id","re");
    char id[48];
    if (!f || !fgets(id,sizeof(id),f)) return 3;
    fclose(f);
    id[strcspn(id,"\n")]=0;
    if (strcmp(id,"mt6893mt6359") && strcmp(id,"mt6893_mt6359")) {
        fprintf(stderr,"unexpected card: %s\n",id);
        return 4;
    }
    struct pcm_config cfg={.channels=2,.rate=48000,.period_size=480,.period_count=4,
        .format=PCM_FORMAT_S16_LE,.start_threshold=960,.stop_threshold=1920};
    struct pcm *pcm=pcm_open(0,0,PCM_OUT|PCM_MONOTONIC,&cfg);
    if (!pcm || !pcm_is_ready(pcm)) {
        fprintf(stderr,"pcm_open: %s\n",pcm?pcm_get_error(pcm):"unavailable");
        if (pcm) pcm_close(pcm);
        return 5;
    }
    setbuf(stdout,NULL);
    printf("card=%s rate=48000 sample=s16 channels=2 periods=%u\n",id,pcm_get_buffer_size(pcm));
    int16_t buf[960]={};
    unsigned stamps=0,available=0;
    struct timespec now;
    uint64_t start=millis();
    for (unsigned i=0;i<100;i++) {
        if (argc==2) {
            for (unsigned j=0;j<480;j++) {
                unsigned k=(i%50)*480+j;
                double envelope=k<960?k/960.:k<15840?1.:k<16800?(16800-k)/960.:0.;
                double sample=envelope*128.*sin((i<50?440.:660.)*2.*M_PI*k/48000.);
                buf[2*j]=i<50?(int16_t)sample:0;
                buf[2*j+1]=i>=50?(int16_t)sample:0;
            }
        }
        if (pcm_write(pcm,buf,sizeof(buf))!=0) {
            fprintf(stderr,"write[%u]: %s\n",i,pcm_get_error(pcm));
            pcm_close(pcm);
            return 6;
        }
        if (!pcm_get_htimestamp(pcm,&available,&now)) stamps++;
    }
    uint64_t elapsed=millis()-start;
    pcm_close(pcm);
    printf("frames=48000 samples=%s timestamp_reads=%u elapsed_ms=%" PRIu64 "\n",
           argc==2?"attenuated":"silence",stamps,elapsed);
    return stamps>75 && elapsed>=850 && elapsed<2500 ? 0:7;
}
