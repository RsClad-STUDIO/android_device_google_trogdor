/*
 * Copyright (C) 2024 The LineageOS Project
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/blkpg.h>
#include <linux/fs.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

static int parse_int(const char *arg, int *value)
{
    char *end;
    long parsed;

    errno = 0;
    parsed = strtol(arg, &end, 10);
    if (errno || end == arg || *end != '\0' || parsed <= 0 || parsed > INT_MAX)
        return -1;

    *value = (int)parsed;
    return 0;
}

static int valid_whole_disk_path(const char *path)
{
    static const char prefix[] = "/dev/block/";
    const char *name;
    size_t length;

    if (strncmp(path, prefix, sizeof(prefix) - 1) != 0)
        return 0;
    name = path + sizeof(prefix) - 1;
    length = strlen(name);
    if (length == 0 || strchr(name, '/') != NULL)
        return 0;

    if (strncmp(name, "mmcblk", 6) == 0) {
        const char *digits = name + 6;
        return *digits != '\0' && strlen(digits) <= 2 &&
               strspn(digits, "0123456789") == strlen(digits);
    }
    if (strncmp(name, "nvme", 4) == 0) {
        const char *p = name + 4;
        const char *controller = p;
        while (*p >= '0' && *p <= '9') ++p;
        if (p == controller || *p++ != 'n') return 0;
        const char *ns = p;
        while (*p >= '0' && *p <= '9') ++p;
        return p != ns && *p == '\0';
    }
    return length == 3 && name[0] == 's' && name[1] == 'd' &&
           name[2] >= 'a' && name[2] <= 'z';
}

static int parse_offset(const char *arg, long long *value, int allow_zero)
{
    char *end;
    long long parsed;

    errno = 0;
    parsed = strtoll(arg, &end, 10);
    if (errno || end == arg || *end != '\0' || parsed < 0 ||
        (!allow_zero && parsed == 0))
        return -1;

    *value = parsed;
    return 0;
}

int main(int argc, char **argv)
{
    int part_num;
    long long start;
    long long length;
    int fd;
    struct stat st;

    if (argc != 5) {
        fprintf(stderr, "Usage: %s <disk_dev> <part_num> <start_bytes> <length_bytes>\n", argv[0]);
        return 1;
    }

    if (!valid_whole_disk_path(argv[1])) {
        fprintf(stderr, "Target must be a direct whole-disk node under /dev/block: %s\n", argv[1]);
        return 1;
    }

    if (parse_int(argv[2], &part_num) || part_num != 5 ||
        parse_offset(argv[3], &start, 1) ||
        parse_offset(argv[4], &length, 0)) {
        fprintf(stderr, "Invalid numeric arguments: part_num=%s, start=%s, length=%s\n",
                argv[2], argv[3], argv[4]);
        return 1;
    }

    if (start > LLONG_MAX - length || start % 512 || length % 512) {
        fprintf(stderr, "Invalid partition byte range: start=%lld, length=%lld\n",
                start, length);
        return 1;
    }

    fd = open(argv[1], O_RDWR | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) {
        perror("Failed to open disk device");
        return 1;
    }

    if (fstat(fd, &st) < 0 || !S_ISBLK(st.st_mode)) {
        fprintf(stderr, "Target is not a block device: %s\n", argv[1]);
        close(fd);
        return 1;
    }

    unsigned long long disk_bytes = 0;
    if (ioctl(fd, BLKGETSIZE64, &disk_bytes) < 0 ||
        (unsigned long long)start > disk_bytes ||
        (unsigned long long)length > disk_bytes - (unsigned long long)start) {
        fprintf(stderr, "Partition byte range exceeds target disk size\n");
        close(fd);
        return 1;
    }

    struct blkpg_partition p;
    memset(&p, 0, sizeof(p));
    p.pno = part_num;
    p.start = start;
    p.length = length;

    struct blkpg_ioctl_arg a;
    memset(&a, 0, sizeof(a));
    a.op = BLKPG_RESIZE_PARTITION;
    a.flags = 0;
    a.datalen = sizeof(p);
    a.data = &p;

    if (ioctl(fd, BLKPG, &a) < 0) {
        perror("ioctl BLKPG_RESIZE_PARTITION failed");
        close(fd);
        return 1;
    }

    close(fd);
    return 0;
}
