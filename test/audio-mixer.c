// SPDX-License-Identifier: MIT
// List control values for the verified MT6893 card. Never writes controls.
#include <stdio.h>
#include <string.h>
#include <tinyalsa/asoundlib.h>

int main(void)
{
    char id[48];
    FILE *f=fopen("/proc/asound/card0/id","re");
    if (!f || !fgets(id,sizeof(id),f) || strcmp(id,"mt6893mt6359\n")) return 2;
    fclose(f);
    struct mixer *m=mixer_open(0);
    if (!m) return 3;
    for (unsigned i=0;i<mixer_get_num_ctls(m);++i) {
        struct mixer_ctl *c=mixer_get_ctl(m,i);
        const char *name=mixer_ctl_get_name(c);
        int type=mixer_ctl_get_type(c);
        if (!name || (type!=MIXER_CTL_TYPE_INT && type!=MIXER_CTL_TYPE_BOOL &&
                      type!=MIXER_CTL_TYPE_ENUM)) continue;
        if (!strstr(name,"Left ") && !strstr(name,"Right ") &&
            !strstr(name,"PGA") && !strstr(name,"ADC_L") &&
            !strstr(name,"I2S3_") && !strstr(name,"UL1_CH1") &&
            !strstr(name,"MISO") && !strstr(name,"UL_SRC")) continue;
        int value=mixer_ctl_get_value(c,0);
        printf("%s = %d",name,value);
        if (type==MIXER_CTL_TYPE_ENUM && value>=0 && (unsigned)value<mixer_ctl_get_num_enums(c))
            printf(" %s",mixer_ctl_get_enum_string(c,value));
        if (type==MIXER_CTL_TYPE_INT)
            printf(" [%d,%d]",mixer_ctl_get_range_min(c),mixer_ctl_get_range_max(c));
        puts("");
    }
    mixer_close(m);
    return 0;
}
