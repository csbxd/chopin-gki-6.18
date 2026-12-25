#ifndef _CHOPIN_ION_DRV_H_
#define _CHOPIN_ION_DRV_H_
#include <linux/types.h>
typedef unsigned long ion_phys_addr_t;
struct ion_client;
struct ion_handle;
struct ion_buffer { size_t size; };
struct ion_mm_data { int mm_cmd; };
extern struct ion_device *g_ion_device;
static inline int ion_fd2sec_type(int fd, int *sec_buf, u32 *sec_id, ion_phys_addr_t *pa) { return -EOPNOTSUPP; }
#endif
