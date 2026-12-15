/* SPDX-License-Identifier: Apache-2.0
 * Probe only the layout of app-owned, empty AHardwareBuffers. Never read,
 * display or write pixels, and never print pointers or descriptor numbers.
 */
#include <android/hardware_buffer.h>
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

struct handle {
	int version, fds, words;
	int data[];
};
typedef const struct handle *(*get_handle)(const AHardwareBuffer *);
typedef int (*query_fn)(const struct handle *, int, void *);

static void inspect(get_handle get, query_fn query, uint32_t w, uint32_t h,
		    uint32_t format, uint64_t usage)
{
	AHardwareBuffer_Desc d = {.width=w,.height=h,.layers=1,.format=format,.usage=usage};
	AHardwareBuffer *b = NULL;
	int rc = AHardwareBuffer_allocate(&d, &b);

	printf("width=%u height=%u format=%x usage=%llx result=%d",
	       w,h,format,(unsigned long long)usage,rc);
	if (rc || !b) {
		puts("");
		return;
	}
	AHardwareBuffer_describe(b,&d);
	const struct handle *raw = get(b);
	if (raw && raw->version == sizeof(*raw) && raw->fds >= 1 && raw->fds <= 8 &&
	    raw->words >= 0 && raw->words < 512 && raw->fds + raw->words >= 21) {
		printf(" stride=%u fds=%d words=%d",d.stride,raw->fds,raw->words);
		for (int i=0;i<raw->fds;i++) {
			struct stat st;
			if (!fstat(raw->data[i],&st))
				printf(" bytes%d=%lld",i,(long long)st.st_size);
		}
		if (format == 35 || format == 0x32315659) {
			AHardwareBuffer_Planes planes = {};
			if (!AHardwareBuffer_lockPlanes(b,3,-1,NULL,&planes)) {
				printf(" planes=%u",planes.planeCount);
				for (unsigned j=0;j<planes.planeCount&&j<3;j++) {
					int64_t off = (uintptr_t)planes.planes[j].data-(uintptr_t)planes.planes[0].data;
					printf(" p%u=%u,%u,%lld",j,planes.planes[j].rowStride,
					       planes.planes[j].pixelStride,(long long)off);
				}
				AHardwareBuffer_unlock(b,NULL);
			}
		}
		if (query && (usage & 0x60000)) {
			const int attrs[] = {1,10,11,12,13,14,15,16,17,18,19,20,52};
			for (unsigned i=0;i<sizeof(attrs)/sizeof(attrs[0]);i++) {
				uint64_t answer[4] = {};
				int key = attrs[i];
				rc = query(raw,key,answer);
				if (rc) {
					printf(" err%d=%d",key,rc);
					continue;
				}
				if (key == 1) {
					int slot = -1;
					for (int j=0;j<raw->fds;j++)
						if (raw->data[j] == (int)answer[0]) slot=j;
					printf(" data_slot=%d",slot);
				} else {
					printf(" q%d=%llx",key,(unsigned long long)answer[0]);
				}
			}
		}
	}
	puts("");
	AHardwareBuffer_release(b);
}

int main(void)
{
	void *lib = dlopen("libnativewindow.so", RTLD_NOW | RTLD_LOCAL);
	if (!lib) return 2;
	get_handle get = (get_handle)dlsym(lib,"AHardwareBuffer_getNativeHandle");
	if (!get) return 3;
	void *mtk = dlopen("/vendor/lib64/libgralloc_extra.so", RTLD_NOW | RTLD_LOCAL);
	query_fn query = mtk ? (query_fn)dlsym(mtk,"gralloc_extra_query") : NULL;
	if (!query) fprintf(stderr,"vendor query unavailable: %s\n",dlerror());
	inspect(get,query,640,480,35,0x20003);
	inspect(get,query,642,482,35,0x20003);
	inspect(get,query,1280,720,35,0x20003);
	inspect(get,query,1920,1080,35,0x20003);
	inspect(get,query,640,480,35,0x3);
	inspect(get,query,640,480,34,0x20100);
	inspect(get,query,640,480,17,0x20003);
	inspect(get,query,640,480,0x32315659,0x20003);
	inspect(get,query,1048576,1,33,0x20003);
	inspect(get,query,640,480,35,0x33);
	return query ? 0 : 4;
}
