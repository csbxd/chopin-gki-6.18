// SPDX-License-Identifier: GPL-2.0-only
/* A small offscreen ES3 correctness and transfer check, not an app FPS test. */
#define _GNU_SOURCE
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "failed at %d egl=%x gl=%x\n", \
        __LINE__, eglGetError(), glGetError()); exit(1); } } while (0)

static uint64_t ns(clockid_t c)
{
    struct timespec t;
    CHECK(clock_gettime(c,&t)==0);
    return t.tv_sec * UINT64_C(1000000000) + t.tv_nsec;
}

static void run(int w,int h,int tw,int th)
{
    GLuint tex,fb;
    unsigned char *data=malloc(tw*th), *out=malloc(tw*th*4);
    CHECK(data && out);
    glGenTextures(1,&tex);
    glBindTexture(GL_TEXTURE_2D,tex);
    glTexStorage2D(GL_TEXTURE_2D,1,GL_R8,tw,th);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
    glPixelStorei(GL_UNPACK_ALIGNMENT,1);
    memset(data,19,tw*th);
    glTexSubImage2D(GL_TEXTURE_2D,0,0,0,tw,th,GL_RED,GL_UNSIGNED_BYTE,data);
    for (int k=0;k<w*h;k++)
        data[k]=(k*19+k/127)&255;
    glFinish();
    CHECK(glGetError()==GL_NO_ERROR);
    uint64_t wall=0,cpu=0;
    int count=0;
    for (int j=0;j<9;j++) {
        uint64_t t0=ns(CLOCK_MONOTONIC), t1=ns(CLOCK_THREAD_CPUTIME_ID);
        for (int i=0;i<12;i++) {
            data[0]=(i+1)*(j+1);
            glTexSubImage2D(GL_TEXTURE_2D,0,0,0,w,h,GL_RED,GL_UNSIGNED_BYTE,data);
        }
        uint64_t dt=ns(CLOCK_THREAD_CPUTIME_ID)-t1;
        glFinish();
        if (j) {
            wall+=ns(CLOCK_MONOTONIC)-t0;
            cpu+=dt;
            count+=12;
        }
        CHECK(glGetError()==GL_NO_ERROR);
    }
    glGenFramebuffers(1,&fb);
    glBindFramebuffer(GL_FRAMEBUFFER,fb);
    glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,tex,0);
    CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER)==GL_FRAMEBUFFER_COMPLETE);
    glReadPixels(0,0,tw,th,GL_RGBA,GL_UNSIGNED_BYTE,out);
    CHECK(glGetError()==GL_NO_ERROR);
    for (int y=0;y<th;y++) {
        for (int x=0;x<tw;x++) {
            int value=(x<w && y<h) ? data[y*w+x] : 19;
            CHECK(out[(y*tw+x)*4]==value);
        }
    }
    printf("upload=%dx%d storage=%dx%d count=%d cpu_us=%.2f wall_us=%.2f checked=%d\n",
           w,h,tw,th,count,cpu/1000.0/count,wall/1000.0/count,tw*th);
    glDeleteFramebuffers(1,&fb);
    glDeleteTextures(1,&tex);
    free(data);
    free(out);
}

int main(void)
{
    cpu_set_t mask;
    CPU_ZERO(&mask);
    CPU_SET(7,&mask);
    CHECK(!sched_setaffinity(0,sizeof(mask),&mask));
    EGLDisplay d=eglGetDisplay(EGL_DEFAULT_DISPLAY);
    EGLConfig cfg;
    EGLint count;
    const EGLint attrs[]={EGL_SURFACE_TYPE,EGL_PBUFFER_BIT,EGL_RENDERABLE_TYPE,
                          EGL_OPENGL_ES3_BIT,EGL_NONE};
    const EGLint ctx[]={EGL_CONTEXT_CLIENT_VERSION,3,EGL_NONE};
    const EGLint dim[]={EGL_WIDTH,16,EGL_HEIGHT,16,EGL_NONE};
    CHECK(d && eglInitialize(d,NULL,NULL));
    CHECK(eglChooseConfig(d,attrs,&cfg,1,&count) && count);
    EGLSurface s=eglCreatePbufferSurface(d,cfg,dim);
    EGLContext c=eglCreateContext(d,cfg,EGL_NO_CONTEXT,ctx);
    CHECK(c && s && eglMakeCurrent(d,s,s,c));
    const char *gpu=(const char *)glGetString(GL_RENDERER);
    CHECK(gpu && strstr(gpu,"G77"));
    printf("renderer=%s\n",gpu);
    run(66,66,66,66);
    run(66,66,128,128);
    run(992,655,992,655);
    run(992,655,1024,768);
    eglMakeCurrent(d,EGL_NO_SURFACE,EGL_NO_SURFACE,EGL_NO_CONTEXT);
    eglDestroyContext(d,c);
    eglDestroySurface(d,s);
    eglTerminate(d);
    return 0;
}
