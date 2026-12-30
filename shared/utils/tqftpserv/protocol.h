#ifndef TQFTPSERV_PROTOCOL_H
#define TQFTPSERV_PROTOCOL_H

#include <errno.h>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/*
 * Trogdor uses QRTR over Qualcomm SMD. SMD receive bounce buffers are 4 KiB;
 * the QRTR v1 header is 32 bytes and TFTP DATA adds 4 bytes.
 */
#define TQFTP_MAX_BLKSIZE (4096 - 32 - 4)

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

/* Resolve a 16-bit wire ACK against the small outstanding absolute window.
 * The caller must keep outstanding blocks below one full sequence space. */
static inline int tqftp_ack_to_absolute(size_t last_acked, size_t last_sent,
                                        uint16_t wire_ack, size_t *absolute)
{
    size_t outstanding;
    uint16_t delta;

    if (!absolute || last_sent < last_acked)
        return -1;

    outstanding = last_sent - last_acked;
    if (outstanding > UINT16_MAX)
        return -1;

    delta = (uint16_t)(wire_ack - (uint16_t)last_acked);
    if ((size_t)delta > outstanding || last_acked > SIZE_MAX - delta)
        return -1;

    *absolute = last_acked + delta;
    return 0;
}

/* Classify a WRQ DATA block using an absolute counter and 16-bit wire ID.
 * Returns 1 for the next block, 0 for a duplicate of the last block, -1
 * for an out-of-sequence block or absolute-counter overflow. */
static inline int tqftp_wrq_block_sequence(size_t last_block, uint16_t wire_block,
                                           size_t *next_block)
{
    if (!next_block || last_block == SIZE_MAX)
        return -1;

    if (wire_block == (uint16_t)(last_block + 1)) {
        *next_block = last_block + 1;
        return 1;
    }

    if (last_block && wire_block == (uint16_t)last_block) {
        *next_block = last_block;
        return 0;
    }

    return -1;
}

/* Determine whether a 1-based DATA block terminates this transfer. */
static inline int tqftp_data_is_final(size_t rsize, size_t block,
                                      size_t blksize, size_t payload_size)
{
    if (!block || !blksize || payload_size > blksize ||
        block > SIZE_MAX / blksize)
        return -1;

    if (payload_size < blksize)
        return 1;

    if (rsize && block * blksize > rsize)
        return 1;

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
    if (relative > rsize)
        return 0;
    if (relative == rsize) {
        if (rsize % blksize == 0) {
            *response_size = SIZE_MAX; /* Force the terminal zero-length DATA. */
            return 1;
        }
        return 0;
    }

    remaining = rsize - relative;
    *response_size = remaining < blksize ? remaining : 0;
    return 1;
}

#endif
