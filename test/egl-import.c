// SPDX-License-Identifier: MIT
// Android arm64 standalone Mesa driver probe. Uses real AHardwareBuffer lifetime.
#include <android/hardware_buffer.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

#define REQUIRE(x) do { if (!(x)) { fprintf(stderr, "%s failed, EGL %#x GL %#x\n", \
        #x, eglGetError(), glGetError()); return 1; } } while (0)

struct native_handle;
AHardwareBuffer *linear_buffer(uint32_t, uint32_t, uint32_t, uint64_t, int, void **, struct native_handle **);
void release_linear(void *, struct native_handle *, size_t);
int cpu_access(struct native_handle *,int);

int main(int argc, char **argv) {
    setbuf(stdout, NULL);
    EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (!d || !eglInitialize(d, NULL, NULL)) {
        fprintf(stderr, "display init error %#x\n", eglGetError());
        return 1;
    }
    EGLConfig cfg;
    EGLint count;
    EGLint attrs[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                      EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_NONE};
    EGLint ctx[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
    EGLint dim[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
    REQUIRE(eglChooseConfig(d, attrs, &cfg, 1, &count) && count);
    EGLContext c = eglCreateContext(d, cfg, EGL_NO_CONTEXT, ctx);
    EGLSurface s = eglCreatePbufferSurface(d, cfg, dim);
    REQUIRE(c && s && eglMakeCurrent(d, s, s, c));
    printf("renderer %s\n", glGetString(GL_RENDERER));
    int gpu = argc==2 && !strncmp(argv[1],"--gpu",5);
    const char *renderer = (const char *)glGetString(GL_RENDERER);
    REQUIRE(renderer && (gpu ? (strstr(renderer,"G77") && strstr(renderer,"Panfrost")) :
                              strstr(renderer,"softpipe")!=NULL));
    glClearColor(0.0f,1.0f,0.0f,1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    unsigned char pixel[4]={};
    glReadPixels(3,5,1,1,GL_RGBA,GL_UNSIGNED_BYTE,pixel);
    REQUIRE(glGetError()==GL_NO_ERROR && pixel[0]==0 && pixel[1]==255 && pixel[2]==0 && pixel[3]==255);
    puts("PBUFFER_RGBA_PASS");
    void *(*native)(AHardwareBuffer *) = dlsym(RTLD_DEFAULT,
        "_ZN7android38AHardwareBuffer_to_ANativeWindowBufferEP15AHardwareBuffer");
    PFNEGLCREATEIMAGEKHRPROC create = (PFNEGLCREATEIMAGEKHRPROC)eglGetProcAddress("eglCreateImageKHR");
    PFNEGLDESTROYIMAGEKHRPROC destroy = (PFNEGLDESTROYIMAGEKHRPROC)eglGetProcAddress("eglDestroyImageKHR");
    PFNGLEGLIMAGETARGETTEXTURE2DOESPROC bind =
        (PFNGLEGLIMAGETARGETTEXTURE2DOESPROC)eglGetProcAddress("glEGLImageTargetTexture2DOES");
    REQUIRE(native && create && destroy && bind);
    AHardwareBuffer_Desc desc = {.width=384,.height=384,.layers=1,
        .format=AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM,
        .usage=AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN | AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN |
               AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE | AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT};
    AHardwareBuffer *b = NULL;
    void *ptr = NULL;
    struct native_handle *handle = NULL;
    int ashmem = argc == 2 && strcmp(argv[1], "--ashmem") == 0;
    int direct = gpu && (strcmp(argv[1],"--gpu")==0 || strcmp(argv[1],"--gpu-padded")==0 ||
                         strcmp(argv[1],"--gpu-1080")==0);
    if (argc == 2 && (direct || ashmem || strcmp(argv[1], "--linear") == 0 || strcmp(argv[1], "--padded") == 0)) {
        uint32_t stride = desc.width;
        if (strcmp(argv[1], "--padded") == 0 || strcmp(argv[1], "--gpu-padded")==0 ||
            strcmp(argv[1],"--gpu-1080")==0) {
            desc.width = 1080;
            desc.height = 2400;
            stride = strcmp(argv[1],"--gpu-1080")==0 ? 1080 : 1088;
        }
        b = linear_buffer(desc.width, desc.height, stride, desc.usage, direct?2:ashmem, &ptr, &handle);
        REQUIRE(b);
    } else {
        REQUIRE(argc == 1 || (gpu && !strcmp(argv[1],"--gpu-allocator")));
        REQUIRE(!AHardwareBuffer_allocate(&desc, &b));
    }
    AHardwareBuffer_describe(b, &desc);
    printf("buffer %ux%u stride %u\n", desc.width, desc.height, desc.stride);
    EGLint image_attrs[] = {EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE};
    EGLImageKHR image = create(d, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID, native(b), image_attrs);
    REQUIRE(image);
    GLuint texture, fb;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    bind(GL_TEXTURE_2D, image);
    GLenum err = glGetError();
    printf("bind error %#x\n", err);
    REQUIRE(err == GL_NO_ERROR);
    glGenFramebuffers(1, &fb);
    glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    REQUIRE(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glClearColor(1, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glFinish();
    REQUIRE(glGetError() == GL_NO_ERROR);
    if (!handle) REQUIRE(!AHardwareBuffer_lock(b, AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN, -1, NULL, &ptr));
    if (direct) REQUIRE(!cpu_access(handle,1));
    const uint32_t *data = ptr;
    int ok = 1;
    for (unsigned y=0; y<desc.height; y++)
        for (unsigned x=0; x<desc.width; x++)
            if (data[y*desc.stride+x] != 0xffff00ffu) ok = 0;
    if (handle) {
        for (unsigned y=0; y<desc.height; y++)
            for (unsigned x=desc.width; x<desc.stride; x++)
                if (data[y*desc.stride+x] != 0) ok = 0;
    }
    if (direct) REQUIRE(!cpu_access(handle,0));
    if (!handle) REQUIRE(!AHardwareBuffer_unlock(b, NULL));
    glDeleteFramebuffers(1, &fb);
    glDeleteTextures(1, &texture);
    REQUIRE(destroy(d, image));
    AHardwareBuffer_release(b);
    if (handle) release_linear(ptr, handle, (size_t)desc.stride*desc.height*4);
    eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(d, s);
    eglDestroyContext(d, c);
    eglTerminate(d);
    REQUIRE(ok);
    printf("AHB_RGBA_%ux%u_PASS\n", desc.width, desc.height);
    return 0;
}
