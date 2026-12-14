// SPDX-License-Identifier: GPL-2.0-only
// Check creator lists and SEM_UNDO in a temporary IPC namespace only.
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <mqueue.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/msg.h>
#include <sys/sem.h>
#include <sys/shm.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHECK(expr) do { if (!(expr)) { perror(#expr); _exit(1); } } while (0)
enum { SEGMENTS = 7, ROUNDS = 16 };

static void set_forced(int on)
{
    int fd = open("/proc/sys/kernel/shm_rmid_forced", O_WRONLY | O_CLOEXEC);
    CHECK(fd >= 0);
    CHECK(write(fd, on ? "1\n" : "0\n", 2) == 2);
    CHECK(close(fd) == 0);
}

static void exercise(int forced, int round)
{
    int sem = semget(IPC_PRIVATE, 1, 0600);
    int queue = msgget(IPC_PRIVATE, 0600);
    int wake[2], ids[SEGMENTS];
    struct { long type; int items[SEGMENTS]; } msg = { 1, {0} };
    struct shmid_ds meta;
    CHECK(sem >= 0 && queue >= 0 && pipe(wake) == 0);
    pid_t child = fork();
    CHECK(child >= 0);
    if (!child) {
        struct sembuf op = { .sem_op = 3, .sem_flg = SEM_UNDO };
        close(wake[1]);
        CHECK(semop(sem, &op, 1) == 0);
        for (int i=0; i<SEGMENTS; ++i) {
            int id = shmget(IPC_PRIVATE, 4096, 0600);
            CHECK(id >= 0);
            msg.items[i] = id;
            // Leave two segments entirely unattached to exercise exit_shm.
            if (forced && (i == 2 || i == 4))
                continue;
            uint32_t *base = shmat(id, NULL, 0);
            CHECK(base != (void *)-1);
            base[0] = 0xc100u + 16*round + i;
            // With shm_rmid_forced=1 the last detach destroys the segment.
            // Keep this writer attached until the reader has finished.
            if (!forced) CHECK(shmdt(base) == 0);
        }
        CHECK(msgsnd(queue, &msg, sizeof(msg.items), 0) == 0);
        char b;
        CHECK(read(wake[0], &b, 1) == 1);
        _exit(0);
    }
    close(wake[0]);
    CHECK(msgrcv(queue, &msg, sizeof(msg.items), 1, 0) == sizeof(msg.items));
    memcpy(ids, msg.items, sizeof(ids));
    CHECK(semctl(sem, 0, GETVAL) == 3);
    for (int i=0; i<SEGMENTS; ++i) {
        if (forced && (i == 2 || i == 4)) {
            CHECK(!shmctl(ids[i], IPC_STAT, &meta) && !meta.shm_nattch);
            continue;
        }
        const uint32_t *base = shmat(ids[i], NULL, SHM_RDONLY);
        CHECK(base != (void *)-1);
        CHECK(base[0] == 0xc100u + 16*round + i);
        CHECK(shmdt(base) == 0);
        // Remove the oldest, middle and newest while the creator lives.
        if (i%3 == 0)
            CHECK(shmctl(ids[i], IPC_RMID, NULL) == 0);
    }
    CHECK(write(wake[1], "x", 1) == 1);
    close(wake[1]);
    int status;
    CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) && !WEXITSTATUS(status));
    CHECK(semctl(sem, 0, GETVAL) == 0);
    CHECK(semctl(sem, 0, IPC_RMID) == 0);
    CHECK(msgctl(queue, IPC_RMID, NULL) == 0);
    for (int i=0; i<SEGMENTS; ++i) {
        int ret = shmctl(ids[i], IPC_STAT, &meta);
        if (forced || i%3 == 0) {
            CHECK(ret == -1 && (errno == EINVAL || errno == EIDRM));
        } else {
            CHECK(!ret && meta.shm_cpid == child && meta.shm_nattch == 0);
            CHECK(shmctl(ids[i], IPC_RMID, NULL) == 0);
        }
    }
}

int main(int argc, char **argv)
{
    int both = argc == 2 && !strcmp(argv[1], "--both");
    struct stat a,b;
    alarm(30);
    CHECK(!stat("/proc/self/ns/ipc",&a));
    CHECK(!unshare(CLONE_NEWIPC));
    CHECK(!stat("/proc/self/ns/ipc",&b) && a.st_ino != b.st_ino);
    struct mq_attr opts = { .mq_maxmsg=4, .mq_msgsize=16 };
    mqd_t q = mq_open("/chopin-mq", O_CREAT|O_EXCL|O_RDWR|O_NONBLOCK, 0600, &opts);
    CHECK(q != (mqd_t)-1);
    CHECK(!mq_unlink("/chopin-mq"));
    CHECK(!mq_send(q,"xyz",3,2));
    unsigned prio=0;
    char buf[16];
    CHECK(mq_receive(q,buf,sizeof(buf),&prio)==3 && prio==2 && !memcmp(buf,"xyz",3));
    CHECK(!mq_close(q));
    for (int forced=0; forced<=both; ++forced) {
        if (both) set_forced(forced);
        for (int i=0; i<ROUNDS; ++i) exercise(forced,i);
    }
    printf("IPC_PASS rounds=%d segments=%d forced=%d sem_undo=1 msg=1 posix_mq=1\n",
           ROUNDS*(1+both),SEGMENTS*ROUNDS*(1+both),both);
    return 0;
}
