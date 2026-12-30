#ifndef TQFTPSERV_PROTOCOL_H
#define TQFTPSERV_PROTOCOL_H

#include <errno.h>
#include <limits.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/*
 * Parse an unsigned decimal option without accepting signs or whitespace.
 * The caller supplies protocol-specific inclusive bounds.
 */
static inline int tqftp_parse_uint_option(const char *value, size_t *result,
                                          size_t minimum, size_t maximum)
{
    const unsigned char *p;
    char *end;
    unsigned long long parsed;

    if (!value || !*value || !result || minimum > maximum)
        return -1;

    for (p = (const unsigned char *)value; *p; ++p) {
        if (*p < '0' || *p > '9')
            return -1;
    }

    errno = 0;
    parsed = strtoull(value, &end, 10);
    if (errno == ERANGE || *end != '\0' ||
        parsed < minimum || parsed > maximum)
        return -1;

    *result = (size_t)parsed;
    return 0;
}

/* Parse a non-empty NUL-terminated field entirely inside [cursor, end). */
static inline int tqftp_packet_string(const char **cursor, const char *end,
                                      const char **value)
{
    const char *nul;

    if (!cursor || !*cursor || !end || !value || *cursor >= end)
        return -1;

    nul = memchr(*cursor, '\0', (size_t)(end - *cursor));
    if (!nul || nul == *cursor)
        return -1;

    *value = *cursor;
    *cursor = nul + 1;
    return 0;
}

/* Resolve a zero-based DATA block into a checked file offset and optional
 * final-block payload length. rsize==0 means read until EOF. */
static inline int tqftp_transfer_range(size_t seek, size_t rsize,
                                       size_t block, size_t blksize,
                                       size_t *offset, size_t *response_size)
{
    size_t relative;
    size_t remaining;

    if (!offset || !response_size || !blksize ||
        block > SIZE_MAX / blksize)
        return -1;

    relative = block * blksize;
    if (seek > SIZE_MAX - relative)
        return -1;

    *offset = seek + relative;
    if (*offset > (size_t)SSIZE_MAX)
        return -1;

    if (!rsize) {
        *response_size = 0;
        return 1;
    }
    if (relative >= rsize) {
        *response_size = 0;
        return 0;
    }

    remaining = rsize - relative;
    *response_size = remaining < blksize ? remaining : 0;
    return 1;
}

#endif
