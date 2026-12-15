// SPDX-License-Identifier: GPL-2.0-only
/* Query the paired display processor's read-only capability and DT tables.
 * No tasks, addresses or hardware commands are submitted by this probe.
 */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <unistd.h>

struct mdp_subsystem {
    uint32_t prefix;
    int32_t id;
    uint32_t mask;
    char name[30];
};
struct mdp_info {
    int32_t event[1023];
    struct mdp_subsystem subsys[44];
    uint32_t mutex_base;
};
_Static_assert(sizeof(struct mdp_info) == 6032, "paired 64-bit ABI");

int main(void) {
    int fd = open("/dev/mtk_mdp", O_RDONLY | O_CLOEXEC);
    if (fd < 0) { perror("open"); return 1; }
    struct mdp_info data = {0};
    unsigned int caps = 0;
    if (ioctl(fd, _IOW('x', 10, int), &caps) < 0 ||
        ioctl(fd, _IOW('x', 11, struct mdp_info), &data) < 0) {
        perror("MDP query"); close(fd); return 1;
    }
    close(fd);
    int events = 0, groups = 0;
    for (int i = 0; i < 1023; i++)
        events += data.event[i] >= 0 && data.event[i] < 1024;
    for (int i = 0; i < 44; i++)
        groups += data.subsys[i].name[0] != 0;
    printf("{\"capabilities\":%u,\"structure_bytes\":%zu,\"in_range_events\":%d,"
           "\"named_subsystems\":%d,\"mutex_present\":%s}\n",
           caps, sizeof(data), events, groups, data.mutex_base ? "true" : "false");
    return 0;
}
