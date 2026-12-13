#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <stdio.h>
#include <vulkan/vulkan.h>
#define E(x)                                                                   \
  if (!(x)) {                                                                  \
    printf("EGL failed at %d code 0x%x\n", __LINE__, eglGetError());           \
    return 1;                                                                  \
  }
#define V(x)                                                                   \
  do {                                                                         \
    VkResult r = (x);                                                          \
    if (r != VK_SUCCESS) {                                                     \
      printf("Vulkan failure line=%d code=%d\n", __LINE__, r);                 \
      return 1;                                                                \
    }                                                                          \
  } while (0)
int egltest() {
  EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY);
  EGLint maj, min;
  E(eglInitialize(d, &maj, &min))
  EGLint attrs[] = {EGL_SURFACE_TYPE,
                    EGL_PBUFFER_BIT,
                    EGL_RENDERABLE_TYPE,
                    EGL_OPENGL_ES3_BIT,
                    EGL_RED_SIZE,
                    8,
                    EGL_GREEN_SIZE,
                    8,
                    EGL_BLUE_SIZE,
                    8,
                    EGL_ALPHA_SIZE,
                    8,
                    EGL_NONE};
  EGLConfig cfg;
  EGLint n;
  E(eglChooseConfig(d, attrs, &cfg, 1, &n) && n)
  EGLint pa[] = {EGL_WIDTH, 64, EGL_HEIGHT, 64, EGL_NONE},
         ca[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
  EGLSurface surface = eglCreatePbufferSurface(d, cfg, pa);
  E(surface != EGL_NO_SURFACE)
  EGLContext c = eglCreateContext(d, cfg, EGL_NO_CONTEXT, ca);
  E(c != EGL_NO_CONTEXT)
  E(eglMakeCurrent(d, surface, surface, c))
  printf("EGL %d.%d %s %s\n", maj, min, glGetString(GL_RENDERER),
         glGetString(GL_VERSION));
  glClearColor(1, 0, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  glEnable(GL_SCISSOR_TEST);
  glScissor(0, 0, 32, 64);
  glClearColor(0, 1, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  unsigned char pixel[64][64][4];
  glReadPixels(0, 0, 64, 64, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
  int good = 0;
  for (int y = 0; y < 64; y++)
    for (int x = 0; x < 64; x++)
      good += pixel[y][x][0] == (x >= 32 ? 255 : 0) &&
              pixel[y][x][1] == (x < 32 ? 255 : 0) && !pixel[y][x][2] &&
              pixel[y][x][3] == 255;
  printf("GLES matched %d/4096 error=%#x\n", good, glGetError());
  eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  eglDestroySurface(d, surface);
  eglDestroyContext(d, c);
  eglTerminate(d);
  return good != 4096;
}
int vktest() {
  VkInstance i;
  VkInstanceCreateInfo ic = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  V(vkCreateInstance(&ic, 0, &i));
  uint32_t n = 1;
  VkPhysicalDevice gpu;
  V(vkEnumeratePhysicalDevices(i, &n, &gpu));
  if (!n)
    return 2;
  VkPhysicalDeviceProperties p;
  vkGetPhysicalDeviceProperties(gpu, &p);
  printf("Vulkan %d.%d.%d %s\n", VK_VERSION_MAJOR(p.apiVersion),
         VK_VERSION_MINOR(p.apiVersion), VK_VERSION_PATCH(p.apiVersion),
         p.deviceName);
  float priority = 1;
  VkDeviceQueueCreateInfo qi = {.sType =
                                    VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                .queueFamilyIndex = 0,
                                .queueCount = 1,
                                .pQueuePriorities = &priority};
  VkDeviceCreateInfo di = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                           .queueCreateInfoCount = 1,
                           .pQueueCreateInfos = &qi};
  VkDevice d;
  V(vkCreateDevice(gpu, &di, 0, &d));
  VkQueue q;
  vkGetDeviceQueue(d, 0, 0, &q);
  VkBuffer b;
  VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                           .size = 4096,
                           .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
  V(vkCreateBuffer(d, &bi, 0, &b));
  VkMemoryRequirements req;
  vkGetBufferMemoryRequirements(d, b, &req);
  VkPhysicalDeviceMemoryProperties mem;
  vkGetPhysicalDeviceMemoryProperties(gpu, &mem);
  unsigned t;
  for (t = 0; t < mem.memoryTypeCount; t++)
    if ((req.memoryTypeBits & (1u << t)) &&
        (mem.memoryTypes[t].propertyFlags & 6) == 6)
      break;
  if (t >= mem.memoryTypeCount)
    return 3;
  VkMemoryAllocateInfo mai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                              .allocationSize = req.size,
                              .memoryTypeIndex = t};
  VkDeviceMemory m;
  V(vkAllocateMemory(d, &mai, 0, &m));
  V(vkBindBufferMemory(d, b, m, 0));
  VkCommandPool pool;
  VkCommandPoolCreateInfo pi = {.sType =
                                    VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                .queueFamilyIndex = 0};
  V(vkCreateCommandPool(d, &pi, 0, &pool));
  VkCommandBuffer cb;
  VkCommandBufferAllocateInfo ai = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = pool,
      .commandBufferCount = 1};
  V(vkAllocateCommandBuffers(d, &ai, &cb));
  VkCommandBufferBeginInfo ci = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  V(vkBeginCommandBuffer(cb, &ci));
  vkCmdFillBuffer(cb, b, 0, 4096, 0xabcd1234);
  VkMemoryBarrier mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                        .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
  vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                       VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, 0, 0, 0);
  V(vkEndCommandBuffer(cb));
  VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                     .commandBufferCount = 1,
                     .pCommandBuffers = &cb};
  V(vkQueueSubmit(q, 1, &si, VK_NULL_HANDLE));
  V(vkQueueWaitIdle(q));
  uint32_t *v;
  V(vkMapMemory(d, m, 0, 4096, 0, (void **)&v));
  int ok = 0;
  for (int j = 0; j < 1024; j++)
    ok += v[j] == 0xabcd1234;
  printf("Vulkan queue readback %d/1024\n", ok);
  vkUnmapMemory(d, m);
  vkDestroyCommandPool(d, pool, 0);
  vkDestroyBuffer(d, b, 0);
  vkFreeMemory(d, m, 0);
  vkDestroyDevice(d, 0);
  vkDestroyInstance(i, 0);
  return ok != 1024;
}
int main() {
  setvbuf(stdout, 0, _IONBF, 0);
  int e = egltest();
  int v = vktest();
  return e || v;
}
