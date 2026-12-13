#include <android/looper.h>
#include <android/sensor.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
static long long ms() {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}
int main() {
  ASensorManager *m = ASensorManager_getInstanceForPackage("com.android.shell");
  ALooper *l = ALooper_prepare(ALOOPER_PREPARE_ALLOW_NON_CALLBACKS);
  if (!m || !l)
    return 1;
  ASensorEventQueue *q = ASensorManager_createEventQueue(m, l, 5, NULL, NULL);
  if (!q) {
    puts("sensor queue not available to shell");
    return 2;
  }
  int types[] = {ASENSOR_TYPE_ACCELEROMETER, ASENSOR_TYPE_GYROSCOPE,
                 ASENSOR_TYPE_MAGNETIC_FIELD, ASENSOR_TYPE_LIGHT};
  const ASensor *sensors[4];
  int count[4] = {0}, active[4] = {0};
  for (int i = 0; i < 4; i++) {
    sensors[i] = ASensorManager_getDefaultSensor(m, types[i]);
    if (sensors[i]) {
      int rc = ASensorEventQueue_registerSensor(q, sensors[i], 100000, 0);
      printf("%s register=%d\n", ASensor_getName(sensors[i]), rc);
      active[i] = !rc;
    }
  }
  long long until = ms() + 2100;
  while (ms() < until) {
    ALooper_pollOnce(150, NULL, NULL, NULL);
    ASensorEvent ev[16];
    ssize_t n = ASensorEventQueue_getEvents(q, ev, 16);
    for (int j = 0; j < n; j++)
      for (int i = 0; i < 4; i++)
        if (ev[j].type == types[i] && ev[j].timestamp > 0)
          count[i]++;
  }
  for (int i = 0; i < 4; i++) {
    if (active[i])
      ASensorEventQueue_disableSensor(q, sensors[i]);
    if (sensors[i])
      printf("%s events=%d\n", ASensor_getName(sensors[i]), count[i]);
  }
  ASensorManager_destroyEventQueue(m, q);
  return !(count[0] && count[1] && count[2] && count[3]);
}
