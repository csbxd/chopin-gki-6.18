/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _LINUX_CHOPIN_CAM_CCU_H
#define _LINUX_CHOPIN_CAM_CCU_H

#include <linux/types.h>

#define CCU_MAGICNO 'c'
#define CCU_IOCTL_SET_POWER _IOW(CCU_MAGICNO, 0, int)
#define CCU_IOCTL_ENQUE_COMMAND _IOW(CCU_MAGICNO, 1, int)
#define CCU_IOCTL_DEQUE_COMMAND _IOWR(CCU_MAGICNO, 2, int)
#define CCU_IOCTL_FLUSH_COMMAND _IOW(CCU_MAGICNO, 3, int)
#define CCU_IOCTL_WAIT_AF_IRQ _IOW(CCU_MAGICNO, 8, int)
#define CCU_IOCTL_WAIT_IRQ _IOW(CCU_MAGICNO, 9, int)
#define CCU_IOCTL_SEND_CMD _IOWR(CCU_MAGICNO, 10, int)
#define CCU_IOCTL_SET_RUN_INPUT _IOW(CCU_MAGICNO, 11, int)
#define CCU_CLEAR_IRQ _IOW(CCU_MAGICNO, 12, int)
#define CCU_REGISTER_IRQ_USER_KEY _IOR(CCU_MAGICNO, 13, int)
#define CCU_READ_REGISTER _IOWR(CCU_MAGICNO, 14, int)
#define CCU_WRITE_REGISTER _IOWR(CCU_MAGICNO, 15, int)
#define CCU_IOCTL_SET_WORK_BUF _IOW(CCU_MAGICNO, 18, int)
#define CCU_IOCTL_FLUSH_LOG _IOW(CCU_MAGICNO, 19, int)
#define CCU_IOCTL_GET_CURRENT_FPS _IOR(CCU_MAGICNO, 23, int)
#define CCU_IOCTL_GET_SENSOR_NAME _IOR(CCU_MAGICNO, 25, int)
#define CCU_IOCTL_GET_PLATFORM_INFO _IOR(CCU_MAGICNO, 26, int)
#define CCU_IOCTL_IMPORT_MEM _IOW(CCU_MAGICNO, 27, int)
#define CCU_IOCTL_UPDATE_QOS_REQUEST _IOW(CCU_MAGICNO, 28, int)
#define CCU_IOCTL_UPDATE_CAM_FREQ_REQUEST _IOW(CCU_MAGICNO, 29, int)
#define CCU_IOCTL_LOAD_CCU_BIN _IOW(CCU_MAGICNO, 30, int)
#define CCU_IOCTL_IPC_INIT _IOW(CCU_MAGICNO, 31, int)
#define CCU_IOCTL_IPC_SEND_CMD _IOW(CCU_MAGICNO, 32, int)
#define CCU_IOCTL_ALLOC_MEM _IOW(CCU_MAGICNO, 33, int)
#define CCU_IOCTL_DEALLOC_MEM _IOW(CCU_MAGICNO, 34, int)
#define CCU_IOCTL_GET_IOVA _IOWR(CCU_MAGICNO, 35, int)
#define CCU_READ_STRUCT_SIZE _IOWR(CCU_MAGICNO, 36, int)
#define CCU_IOCTL_PRINT_REG _IOR(CCU_MAGICNO, 37, int)
#define CCU_IOCTL_PRINT_SRAM_LOG _IOR(CCU_MAGICNO, 38, int)

int chopin_cam_ccu_is_ready(void);
int chopin_cam_ccu_power_on(void);
int chopin_cam_ccu_power_off(void);
int chopin_cam_ccu_send_cmd(u32 feature, u32 command, u32 slot,
			    const void *input, u32 input_bytes,
			    void *output, u32 output_bytes);

#endif
