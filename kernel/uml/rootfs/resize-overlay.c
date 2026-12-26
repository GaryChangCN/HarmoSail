// SPDX-License-Identifier: GPL-2.0-only
// One-shot init for a private, unmounted COPY of the Debian writable disk.
// Never continue into normal init. Only a verified resize requests a reboot.
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/wait.h>
#include <unistd.h>

static int run(char *const argv[])
{
    pid_t child = fork();
    if (child < 0) return -1;
    if (!child) {
        execv(argv[0], argv);
        _exit(127);
    }
    int status;
    while (waitpid(child, &status, 0) < 0)
        if (errno != EINTR) return -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static int resize_copy(char *disk, char *target)
{
    if (strcmp(target, "2048M") && strcmp(target, "4096M") && strcmp(target, "8192M")) return -1;
    int status = run((char *[]){"/sbin/e2fsck", "-p", "-f", disk, NULL});
    if (status != 0 && status != 1) return -1;
    if (run((char *[]){"/sbin/resize2fs", disk, target, NULL})) return -1;
    return run((char *[]){"/sbin/e2fsck", "-f", "-n", disk, NULL});
}

static int maintain(void)
{
    if (mount("devtmpfs", "/dev", "devtmpfs", 0, NULL) ||
        mount("sysfs", "/sys", "sysfs", 0, NULL) ||
        mount("proc", "/proc", "proc", 0, NULL)) return -1;
    char cmdline[4096];
    int fd = open("/proc/cmdline", O_RDONLY);
    if (fd < 0) return -1;
    ssize_t n = read(fd, cmdline, sizeof(cmdline) - 1);
    close(fd);
    if (n < 1 || n == sizeof(cmdline) - 1) return -1;
    cmdline[n] = 0;
    char *target = NULL;
    for (char *arg = strtok(cmdline, " \n"); arg; arg = strtok(NULL, " \n")) {
        if (!strcmp(arg, "harmosail.resize=2048")) target = "2048M";
        if (!strcmp(arg, "harmosail.resize=4096")) target = "4096M";
        if (!strcmp(arg, "harmosail.resize=8192")) target = "8192M";
    }
    return target ? resize_copy("/dev/ubdb", target) : -1;
}

int main(void)
{
    if (getpid() != 1) return 1;
    int result = maintain();
    sync();
    reboot(result == 0 ? RB_AUTOBOOT : RB_POWER_OFF);
    return 1;
}
