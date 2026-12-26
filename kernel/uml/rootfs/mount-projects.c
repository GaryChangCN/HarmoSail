// SPDX-License-Identifier: GPL-2.0-only
// Early boot, before any user processes run. Never mask a nonempty directory.
#include <dirent.h>
#include <errno.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

static int ensure_directory(const char *path)
{
    struct stat st;
    if (mkdir(path, 0755) && errno != EEXIST) return -1;
    return lstat(path, &st) || !S_ISDIR(st.st_mode) ? -1 : 0;
}

int main(void)
{
    const char *path = "/newroot/mnt/projects";
    struct stat user;
    if (ensure_directory("/newroot/mnt") || ensure_directory(path) ||
        lstat("/newroot/home/debian", &user) || !S_ISDIR(user.st_mode)) return 1;
    DIR *dir = opendir(path);
    if (!dir) return 1;
    errno = 0;
    struct dirent *e;
    while ((e = readdir(dir))) {
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) break;
    }
    int busy = e != NULL || errno;
    closedir(dir);
    if (busy || mount("/dev/ubdc", path, "ext4", MS_SYNCHRONOUS | MS_NOATIME | MS_NODEV | MS_NOSUID, NULL))
        return 1;
    if (chown(path, user.st_uid, user.st_gid) || chmod(path, 0750)) return 1;
    return 0;
}
