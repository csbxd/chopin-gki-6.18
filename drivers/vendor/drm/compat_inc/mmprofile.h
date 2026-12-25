#ifndef _CHOPIN_MMPROFILE_H_
#define _CHOPIN_MMPROFILE_H_
#include <linux/types.h>
typedef unsigned int mmp_event;
enum mmp_log_type {
	MMPROFILE_FLAG_START = 1,
	MMPROFILE_FLAG_END = 2,
	MMPROFILE_FLAG_PULSE = 4,
	MMPROFILE_FLAG_EVENT_SEPARATOR = 8,
	MMPROFILE_FLAG_SYSTRACE = 0x80000000,
};
enum mmp_metadata_type {
	MMPROFILE_META_STRING_MBS = 1,
	MMPROFILE_META_STRING_WCS,
	MMPROFILE_META_STRUCTURE,
	MMPROFILE_META_BITMAP,
	MMPROFILE_META_RAW,
	MMPROFILE_META_USER = 0x10000000,
	MMPROFILE_META_USER_M4U_REG,
	MMPROFILE_META_USER_M4U_REG_EXT,
};
enum mmp_pixel_format {
	MMPROFILE_BITMAP_RGB565 = 1,
	MMPROFILE_BITMAP_RGB888,
	MMPROFILE_BITMAP_BGRA8888,
	MMPROFILE_BITMAP_BGR888,
	MMPROFILE_BITMAP_RGBA8888,
	MMPROFILE_BITMAP_BPP32,
};
struct mmp_metadata_bitmap_t {
	unsigned int data1, data2, width, height;
	enum mmp_pixel_format format;
	unsigned int start_pos, bpp;
	int pitch;
	unsigned int data_size, down_sample_x, down_sample_y;
	void *p_data;
};
struct mmp_metadata_t {
	unsigned int data1, data2;
	enum mmp_metadata_type data_type;
	unsigned int size;
	void *p_data;
};
#define MMP_ROOT_EVENT 1
static inline mmp_event mmprofile_register_event(mmp_event parent, const char *name) { return 0; }
static inline mmp_event mmprofile_find_event(mmp_event parent, const char *name) { return 0; }
static inline void mmprofile_enable_event(mmp_event event, long enable) { }
static inline void mmprofile_enable_event_recursive(mmp_event event, long enable) { }
static inline void mmprofile_enable(int enable) { }
static inline void mmprofile_start(int start) { }
static inline long mmprofile_log_ex(mmp_event event, enum mmp_log_type type, unsigned long d1, unsigned long d2) { return 0; }
static inline long mmprofile_log_meta_bitmap(mmp_event event, enum mmp_log_type type, struct mmp_metadata_bitmap_t *p) { return 0; }
static inline long mmprofile_log_meta_string(mmp_event event, enum mmp_log_type type, const char *str) { return 0; }
static inline long mmprofile_log_meta_structure(mmp_event event, enum mmp_log_type type, struct mmp_metadata_t *p) { return 0; }
#endif
#ifndef MMPROFILE_BITMAP_YUYV
#define MMPROFILE_BITMAP_YUYV MMPROFILE_BITMAP_BPP32
#define MMPROFILE_BITMAP_YVYU MMPROFILE_BITMAP_BPP32
#define MMPROFILE_BITMAP_UYVY MMPROFILE_BITMAP_BPP32
#define MMPROFILE_BITMAP_VYUY MMPROFILE_BITMAP_BPP32
static inline long mmprofile_log_meta_yuv_bitmap(mmp_event event, enum mmp_log_type type, struct mmp_metadata_bitmap_t *p) { return 0; }
static inline long mmprofile_log_meta(mmp_event event, enum mmp_log_type type, struct mmp_metadata_t *p) { return 0; }
#endif
