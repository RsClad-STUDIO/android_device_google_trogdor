/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Unprivileged client for the init-managed userdata GPT helper.
 * This process never opens a block device and has no CAP_SYS_ADMIN.
 */
#include <cutils/sockets.h>

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#define MAX_REPLY 64

static int parse_u64(const char *text, uint64_t *value)
{
    char *end;
    unsigned long long parsed;

    if (text == NULL || value == NULL || *text == '\0' ||
        strspn(text, "0123456789") != strlen(text))
        return -1;

    errno = 0;
    parsed = strtoull(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0')
        return -1;

    *value = (uint64_t)parsed;
    return 0;
}

static int write_all(int fd, const char *data, size_t length)
{
    size_t offset = 0;

    while (offset < length) {
        ssize_t count = write(fd, data + offset, length - offset);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            return -1;
        offset += (size_t)count;
    }
    return 0;
}

static int read_reply(int fd, char *reply, size_t capacity)
{
    size_t used = 0;

    while (used + 1 < capacity) {
        char byte;
        ssize_t count = read(fd, &byte, 1);
        if (count < 0 && errno == EINTR)
            continue;
        if (count != 1)
            return -1;
        if (byte == '\n') {
            reply[used] = '\0';
            return 0;
        }
        if (byte == '\r' || byte == '\0')
            return -1;
        reply[used++] = byte;
    }
    return -1;
}

int main(int argc, char **argv)
{
    uint64_t start_bytes, length_bytes;
    char request[96];
    char reply[MAX_REPLY];
    struct timeval timeout = {.tv_sec = 5, .tv_usec = 0};
    int fd;
    int length;

    if (argc != 3 || parse_u64(argv[1], &start_bytes) != 0 ||
        parse_u64(argv[2], &length_bytes) != 0 || length_bytes == 0 ||
        start_bytes % 512 != 0 || length_bytes % 512 != 0 ||
        start_bytes > UINT64_MAX - length_bytes) {
        fprintf(stderr, "Usage: %s <start_bytes> <length_bytes>\n", argv[0]);
        return 2;
    }

    fd = socket_local_client("userdata_gpt", ANDROID_SOCKET_NAMESPACE_RESERVED,
                             SOCK_STREAM);
    if (fd < 0) {
        perror("connect userdata_gpt");
        return 1;
    }

    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));

    length = snprintf(request, sizeof(request), "RESIZE %llu %llu\n",
                      (unsigned long long)start_bytes,
                      (unsigned long long)length_bytes);
    if (length < 0 || (size_t)length >= sizeof(request) ||
        write_all(fd, request, (size_t)length) != 0 ||
        read_reply(fd, reply, sizeof(reply)) != 0) {
        perror("userdata_gpt IPC");
        close(fd);
        return 1;
    }

    close(fd);
    if (strcmp(reply, "OK") != 0) {
        fprintf(stderr, "userdata_gpt rejected resize: %s\n", reply);
        return 1;
    }

    return 0;
}
