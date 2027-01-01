/*
 * Copyright (C) 2024 The LineageOS Project
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/blkpg.h>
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
    if (errno || end == arg || *end != '\\0' || parsed <= 0 || parsed > INT_MAX)
        return -1;

    *value = (int)parsed;
    return 0;
}

static int parse_offset(const char *arg, long long *value, int allow_zero)
{
    char *end;
    long long parsed;

    errno = 0;
    parsed = strtoll(arg, &end, 10);
    if (errno || end == arg || *end != '\\0' || parsed < 0 ||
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
        fprintf(stderr, "Usage: %s <disk_dev> <part_num> <start_bytes> <length_bytes>\\n", argv[0]);
        return 1;
    }

    if (parse_int(argv[2], &part_num) ||
        parse_offset(argv[3], &start, 1) ||
        parse_offset(argv[4], &length, 0)) {
        fprintf(stderr, "Invalid numeric arguments: part_num=%s, start=%s, length=%s\\n",
                argv[2], argv[3], argv[4]);
        return 1;
    }

    if (start > LLONG_MAX - length || start % 512 || length % 512) {
        fprintf(stderr, "Invalid partition byte range: start=%lld, length=%lld\\n",
                start, length);
        return 1;
    }

    fd = open(argv[1], O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        perror("Failed to open disk device");
        return 1;
    }

    if (fstat(fd, &st) < 0 || !S_ISBLK(st.st_mode)) {
        fprintf(stderr, "Target is not a block device: %s\\n", argv[1]);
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
