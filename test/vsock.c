// SPDX-License-Identifier: GPL-2.0-only
// Two-ended transport test using fixed synthetic bytes only, no filesystem or
// IP.
#define _GNU_SOURCE
#include <errno.h>
#include <linux/vm_sockets.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/reboot.h>
#include <sys/socket.h>
#include <unistd.h>

enum { LAB_CID = 17242, LAB_PORT = 48217, BLOCKS = 32, SIZE = 4096 };
#define CHECK(x)                                                               \
  do {                                                                         \
    if (!(x)) {                                                                \
      perror(#x);                                                              \
      return 1;                                                                \
    }                                                                          \
  } while (0)

static int transfer(int fd, int sending, unsigned seed) {
  unsigned char data[SIZE], expected[SIZE];
  for (unsigned block = 0; block < BLOCKS; block++) {
    for (unsigned i = 0; i < SIZE; i++)
      expected[i] = (seed + i * 7 + block * 31 + (i >> 8)) & 255;
    for (int pos = 0; pos < SIZE;) {
      ssize_t n = sending ? send(fd, expected + pos, SIZE - pos, MSG_NOSIGNAL)
                          : recv(fd, data + pos, SIZE - pos, 0);
      if (n < 0 && errno == EINTR)
        continue;
      CHECK(n > 0);
      pos += n;
    }
    if (!sending && memcmp(data, expected, SIZE)) {
      fprintf(stderr, "pattern mismatch on block %u\n", block);
      return 1;
    }
  }
  return 0;
}

static int exchange(int guest) {
  struct sockaddr_vm peer = {.svm_family = AF_VSOCK,
                             .svm_cid =
                                 guest ? VMADDR_CID_HOST : VMADDR_CID_ANY,
                             .svm_port = LAB_PORT};
  int fd = socket(AF_VSOCK, SOCK_STREAM | SOCK_CLOEXEC, 0);
  CHECK(fd >= 0);
  if (guest) {
    CHECK(connect(fd, (struct sockaddr *)&peer, sizeof(peer)) == 0);
  } else {
    CHECK(bind(fd, (struct sockaddr *)&peer, sizeof(peer)) == 0);
    CHECK(listen(fd, 1) == 0);
    puts("VSOCK_READY");
    socklen_t len = sizeof(peer);
    int conn = accept4(fd, (struct sockaddr *)&peer, &len, SOCK_CLOEXEC);
    CHECK(conn >= 0 && len == sizeof(peer) && peer.svm_cid == LAB_CID);
    close(fd);
    fd = conn;
  }
  if (transfer(fd, guest, 13) || transfer(fd, !guest, 179))
    return 1;
  char ok = 0;
  if (guest) {
    CHECK(send(fd, "Y", 1, MSG_NOSIGNAL) == 1);
    CHECK(recv(fd, &ok, 1, 0) == 1 && ok == 'Z');
  } else {
    CHECK(recv(fd, &ok, 1, 0) == 1 && ok == 'Y');
    CHECK(send(fd, "Z", 1, MSG_NOSIGNAL) == 1);
  }
  close(fd);
  puts(guest ? "VSOCK_GUEST_131072_PASS" : "VSOCK_HOST_131072_PASS");
  return 0;
}

int main(int argc, char **argv) {
  int guest = getpid() == 1;
  if (!guest && (argc != 2 || strcmp(argv[1], "--host")))
    return 2;
  setbuf(stdout, NULL);
  alarm(20);
  int rc = exchange(guest);
  if (guest) {
    if (rc)
      puts("VSOCK_GUEST_FAIL");
    reboot(RB_POWER_OFF);
  }
  return rc;
}
