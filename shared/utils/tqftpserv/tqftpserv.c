/*
 * Copyright (c) 2018, Linaro Ltd.
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *
 * 1. Redistributions of source code must retain the above copyright notice,
 * this list of conditions and the following disclaimer.
 *
 * 2. Redistributions in binary form must reproduce the above copyright notice,
 * this list of conditions and the following disclaimer in the documentation
 * and/or other materials provided with the distribution.
 *
 * 3. Neither the name of the copyright holder nor the names of its contributors
 * may be used to endorse or promote products derived from this software without
 * specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
 * LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGE.
 */
#include <arpa/inet.h>
#include <sys/stat.h>
#include <sys/select.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <libgen.h>
#include <libqrtr.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <unistd.h>

#include "list.h"
#include "translate.h"
#include "protocol.h"

#define MAX(x, y) ((x) > (y) ? (x) : (y))

enum {
	OP_RRQ = 1,
	OP_WRQ,
	OP_DATA,
	OP_ACK,
	OP_ERROR,
	OP_OACK,
};

struct tftp_client {
	struct list_head node;

	struct sockaddr_qrtr sq;

	int sock;
	int fd;
	struct translate_write write;

	size_t block;       /* Absolute last ACKed DATA block. */
	size_t last_sent;   /* Absolute highest DATA block sent. */
	bool final_sent;

	size_t blksize;
	size_t rsize;
	size_t wsize;
	size_t seek;
	unsigned int timeoutms;
};

static struct list_head readers = LIST_INIT(readers);
static struct list_head writers = LIST_INIT(writers);

static ssize_t tftp_send_data(struct tftp_client *client,
                              size_t block, size_t offset,
                              size_t response_size)
{
	ssize_t len;
	char *buf;
	char *p;

	if (client->blksize > TQFTP_MAX_BLKSIZE) {
		errno = EMSGSIZE;
		return -1;
	}

	buf = malloc(4 + client->blksize);
	if (!buf)
		return -1;
	p = buf;

	*p++ = 0;
	*p++ = OP_DATA;

	*p++ = (block >> 8) & 0xff;
	*p++ = block & 0xff;

	if (response_size == SIZE_MAX) {
		len = 0;
	} else {
		len = pread(client->fd, p, client->blksize, (off_t)offset);
		if (len < 0) {
			printf("[TQFTP] failed to read data\n");
			free(buf);
			return len;
		}

		if (response_size && (size_t)len < response_size) {
			printf("[TQFTP] requested final payload exceeds available file data\n");
			free(buf);
			errno = EIO;
			return -1;
		}
	}

	p += response_size == SIZE_MAX ? 0 :
		(response_size ? response_size : (size_t)len);

	// printf("[TQFTP] Sending %zd bytes of DATA\n", p - buf);
	len = send(client->sock, buf, p - buf, 0);

	free(buf);

	return len;
}


static int tftp_send_ack(int sock, int block)
{
	struct {
		uint16_t opcode;
		uint16_t block;
	} ack = { htons(OP_ACK), htons(block) };

	return send(sock, &ack, sizeof(ack), 0);
}

static int tftp_send_oack(int sock, size_t *blocksize, size_t *tsize,
                          size_t *wsize, unsigned int *timeoutms,
                          size_t *rsize, size_t *seek)
{
	char buf[512];
	char *p = buf;
	int n;

	*p++ = 0;
	*p++ = OP_OACK;

	if (blocksize) {
		strcpy(p, "blksize");
		p += 8;

		n = sprintf(p, "%zu", *blocksize);
		p += n;
		*p++ = '\0';
	}

	if (timeoutms) {
		strcpy(p, "timeoutms");
		p += 10;

		n = sprintf(p, "%u", *timeoutms);
		p += n;
		*p++ = '\0';
	}

	if (tsize) {
		strcpy(p, "tsize");
		p += 6;

		n = sprintf(p, "%zu", *tsize);
		p += n;
		*p++ = '\0';
	}

	if (wsize) {
		strcpy(p, "wsize");
		p += 6;

		n = sprintf(p, "%zu", *wsize);
		p += n;
		*p++ = '\0';
	}

	if (rsize) {
		strcpy(p, "rsize");
		p += 6;

		n = sprintf(p, "%zu", *rsize);
		p += n;
		*p++ = '\0';
	}

	if (seek) {
		strcpy(p, "seek");
		p += 5;

		n = sprintf(p, "%zu", *seek);
		p += n;
		*p++ = '\0';
	}

	return send(sock, buf, p - buf, 0);
}

static int tftp_send_error(int sock, int code, const char *msg)
{
	size_t len;
	char *buf;
	int rc;

	len = 4 + strlen(msg) + 1;

	buf = calloc(1, len);
	if (!buf)
		return -1;

	*(uint16_t*)buf = htons(OP_ERROR);
	*(uint16_t*)(buf + 2) = htons(code);
	strcpy(buf + 4, msg);

	rc = send(sock, buf, len, 0);
	free(buf);
	return rc;
}

static void handle_rrq(const char *buf, size_t len, struct sockaddr_qrtr *sq)
{
	struct tftp_client *client;
	const char *filename;
	const char *value;
	const char *mode;
	const char *opt;
	struct stat sb;
	const char *p;
	size_t tsize = 0;
	bool tsize_requested = false;
	size_t blksize = 512;
	unsigned int timeoutms = 1000;
	size_t rsize = 0;
	size_t wsize = 1;
	size_t seek = 0;
	bool seek_requested = false;
	bool do_oack = false;
	int sock;
	int ret;
	int fd;

	if (len < 4) {
        printf("[TQFTP] short RRQ packet, reject\n");
        return;
    }

    p = buf + 2;
    if (tqftp_packet_string(&p, buf + len, &filename) < 0 ||
        tqftp_packet_string(&p, buf + len, &mode) < 0) {
        printf("[TQFTP] malformed RRQ fields, reject\n");
        return;
    }

	if (strcasecmp(mode, "octet")) {
		/* XXX: error */
		printf("[TQFTP] not octet, reject\n");
		return;
	}

	printf("[TQFTP] RRQ: %s (%s)\n", filename, mode);

	if (p < buf + len) {
		do_oack = true;

		while (p < buf + len) {
			size_t parsed;

			if (tqftp_packet_string(&p, buf + len, &opt) < 0 ||
			    tqftp_packet_string(&p, buf + len, &value) < 0) {
				printf("[TQFTP] malformed RRQ option, reject\n");
				return;
			}

			if (!strcmp(opt, "blksize")) {
				if (tqftp_parse_uint_option(value, &parsed, 8, TQFTP_MAX_BLKSIZE) < 0)
					return;
				blksize = parsed;
			} else if (!strcmp(opt, "timeoutms")) {
				if (tqftp_parse_uint_option(value, &parsed, 1, 60000) < 0)
					return;
				timeoutms = parsed;
			} else if (!strcmp(opt, "tsize")) {
				if (tqftp_parse_uint_option(value, &parsed, 0, SSIZE_MAX) < 0)
					return;
				tsize = parsed;
				tsize_requested = true;
			} else if (!strcmp(opt, "rsize")) {
				if (tqftp_parse_uint_option(value, &parsed, 0, 100 * 1024 * 1024) < 0)
					return;
				rsize = parsed;
			} else if (!strcmp(opt, "seek")) {
				if (tqftp_parse_uint_option(value, &parsed, 0, SSIZE_MAX) < 0)
					return;
				seek = parsed;
				seek_requested = true;
			} else if (!strcmp(opt, "wsize")) {
				if (tqftp_parse_uint_option(value, &parsed, 1, 64) < 0)
					return;
				wsize = parsed;
			} else {
				printf("[TQFTP] Ignoring unknown option '%s'\n", opt);
			}
		}
	}

	sock = qrtr_open(0);
	if (sock < 0) {
		/* XXX: error */
		printf("[TQFTP] unable to create new qrtr socket, reject\n");
		return;
	}
	if (sock >= FD_SETSIZE) {
		printf("[TQFTP] QRTR socket exceeds select() descriptor limit\n");
		close(sock);
		return;
	}

	ret = connect(sock, (struct sockaddr *)sq, sizeof(*sq));
	if (ret < 0) {
		printf("[TQFTP] unable to connect new qrtr socket to remote\n");
		close(sock);
		return;
	}

	fd = translate_open(filename, O_RDONLY);
	if (fd < 0) {
		printf("[TQFTP] unable to open %s (%d), reject\n", filename, errno);
		tftp_send_error(sock, 1, "file not found");
		close(sock);
		return;
	}

	if (tsize_requested) {
		if (fstat(fd, &sb) < 0 || sb.st_size < 0) {
			printf("[TQFTP] unable to determine file size for %s\n", filename);
			close(fd);
			close(sock);
			return;
		}
		tsize = (size_t)sb.st_size;
	}

	client = calloc(1, sizeof(*client));
	if (!client) {
		close(fd);
		close(sock);
		return;
	}
	client->sq = *sq;
	client->sock = sock;
	client->fd = fd;
	client->write.dirfd = -1;
	client->write.fd = -1;
	client->blksize = blksize;
	client->rsize = rsize;
	client->wsize = wsize;
	client->seek = seek;
	client->timeoutms = timeoutms;

	// printf("[TQFTP] new reader added\n");

	list_add(&readers, &client->node);

	if (do_oack) {
		ret = tftp_send_oack(client->sock, &blksize,
				     tsize_requested ? &tsize : NULL,
				     wsize ? &wsize : NULL,
				     &client->timeoutms,
				     rsize ? &rsize : NULL,
				     seek_requested ? &seek : NULL);
		if (ret < 2)
			ret = -1;
	} else {
		ret = tftp_send_data(client, 1, 0, 0);
		if (ret >= 4) {
			client->last_sent = 1;
			int final = tqftp_data_is_final(client->rsize, 1,
							client->blksize,
							(size_t)ret - 4);
			if (final < 0)
				ret = -1;
			else
				client->final_sent = final;
		} else {
			ret = -1;
		}
	}
	if (ret < 0) {
		printf("[TQFTP] failed to start RRQ transfer\n");
		list_del(&client->node);
		close(client->sock);
		close(client->fd);
		free(client);
	}
}

static void handle_wrq(const char *buf, size_t len, struct sockaddr_qrtr *sq)
{
	struct tftp_client *client;
	const char *filename;
	const char *mode;
	int sock;
	int ret;

	if (len < 4) {
		printf("[TQFTP] short WRQ packet, reject\n");
		return;
	}
	{
		const char *p = buf + 2;
		const char *end = buf + len;
		if (tqftp_packet_string(&p, end, &filename) < 0 ||
		    tqftp_packet_string(&p, end, &mode) < 0 || p != end) {
			printf("[TQFTP] malformed WRQ fields, reject\n");
			return;
		}
	}

	if (strcasecmp(mode, "octet")) {
		printf("[TQFTP] not octet, reject\n");
		return;
	}

	printf("[TQFTP] WRQ: %s (%s)\n", filename, mode);

	sock = qrtr_open(0);
	if (sock < 0) {
		printf("[TQFTP] unable to create new qrtr socket, reject\n");
		return;
	}
	if (sock >= FD_SETSIZE) {
		printf("[TQFTP] QRTR socket exceeds select() descriptor limit\n");
		close(sock);
		return;
	}

	ret = connect(sock, (struct sockaddr *)sq, sizeof(*sq));
	if (ret < 0) {
		printf("[TQFTP] unable to connect new qrtr socket to remote\n");
		close(sock);
		return;
	}

	client = calloc(1, sizeof(*client));
	if (!client) {
		close(sock);
		return;
	}
	client->sock = sock;
	client->fd = -1;
	client->write.dirfd = -1;
	client->write.fd = -1;
	client->sq = *sq;

	if (translate_write_begin(filename, &client->write) < 0) {
		printf("[TQFTP] unable to prepare %s (%d), reject\n", filename, errno);
		tftp_send_error(sock, 2, "unable to prepare destination");
		close(sock);
		free(client);
		return;
	}

	ret = tftp_send_ack(client->sock, 0);
	if (ret < 0) {
		printf("[TQFTP] unable to send initial ACK\n");
		translate_write_abort(&client->write);
		close(sock);
		free(client);
		return;
	}

	list_add(&writers, &client->node);
}

static int handle_reader(struct tftp_client *client)
{
	struct sockaddr_qrtr sq;
	size_t block;
	size_t target;
	size_t acked;
	uint16_t last;
	char buf[128];
	socklen_t sl;
	ssize_t len;
	ssize_t n = 0;
	int opcode;
	int ret;

	sl = sizeof(sq);
	len = recvfrom(client->sock, buf, sizeof(buf), MSG_TRUNC, (void *)&sq, &sl);
	if (len < 0) {
		ret = -errno;
		if (ret != -ENETRESET)
			fprintf(stderr, "[TQFTP] recvfrom failed: %d\n", ret);
		return -1;
	}

	if (len < 2 || len > sizeof(buf))
		return -1;

	/* Drop unsolicited messages */
	if (sq.sq_node != client->sq.sq_node ||
	    sq.sq_port != client->sq.sq_port) {
		printf("[TQFTP] Discarding spoofed message\n");
		return -1;
	}

	opcode = ((unsigned char)buf[0] << 8) | (unsigned char)buf[1];
	if (opcode == OP_ERROR) {
		if (len < 5 || !memchr(buf + 4, '\0', len - 4))
			return -1;
		{
			int error_code = ((unsigned char)buf[2] << 8) |
					 (unsigned char)buf[3];

			if (error_code == 9)
				printf("[TQFTP] Remote reported end of transfer: %s\n", buf + 4);
			else
				printf("[TQFTP] Remote returned error %d: %s\n",
				       error_code, buf + 4);
		}
		return -1;
	} else if (opcode != OP_ACK || len != 4) {
		printf("[TQFTP] Expected ACK, got %d\n", opcode);
		return -1;
	}

	last = ((unsigned char)buf[2] << 8) | (unsigned char)buf[3];
	// printf("[TQFTP] Got ack for %d\n", last);

	if (tqftp_ack_to_absolute(client->block, client->last_sent,
				  last, &acked) < 0) {
		printf("[TQFTP] ACK block is outside the outstanding window\n");
		return -1;
	}
	client->block = acked;

	/* A short DATA packet (including the zero-byte terminal packet) has
	 * been acknowledged. No further DATA blocks belong to this transfer. */
	if (client->final_sent && client->block >= client->last_sent)
		return 0;

	if (client->block == SIZE_MAX ||
	    client->wsize > SIZE_MAX - client->block)
		return -1;
	target = client->block + client->wsize;
	if (target == SIZE_MAX)
		return -1;

	for (block = client->block + 1; block <= target; block++) {
		size_t offset;
		size_t response_size;
		size_t payload_size;
		int range = tqftp_transfer_range(client->seek, client->rsize,
						 block - 1, client->blksize,
						 &offset, &response_size);

		if (range < 0) {
			printf("[TQFTP] invalid RRQ transfer offset\n");
			return -1;
		}
		if (range == 0)
			break;

		n = tftp_send_data(client, block, offset, response_size);
		if (n < 0) {
			printf("[TQFTP] Sent block %zu failed: %zd\n", block, n);
			return -1;
		}
		if (n < 4) {
			printf("[TQFTP] DATA datagram send returned an invalid length\n");
			return -1;
		}

		payload_size = (size_t)n - 4;
		if (block > client->last_sent)
			client->last_sent = block;

		ret = tqftp_data_is_final(client->rsize, block,
					  client->blksize, payload_size);
		if (ret < 0) {
			printf("[TQFTP] invalid DATA payload length or block range\n");
			return -1;
		}
		if (ret) {
			client->final_sent = true;
			break;
		}
	}

	return 1;
}

static int handle_writer(struct tftp_client *client)
{
	struct sockaddr_qrtr sq;
	uint16_t block;
	size_t next_block;
	size_t payload;
	char buf[516];
	socklen_t sl;
	ssize_t len;
	int opcode;
	int ret;

	sl = sizeof(sq);
	len = recvfrom(client->sock, buf, sizeof(buf), MSG_TRUNC, (void *)&sq, &sl);
	if (len < 0) {
		ret = -errno;
		if (ret != -ENETRESET)
			fprintf(stderr, "[TQFTP] recvfrom failed: %d\n", ret);
		return -1;
	}

	/* Drop unsolicited messages */
	if (sq.sq_node != client->sq.sq_node ||
	    sq.sq_port != client->sq.sq_port)
		return -1;

	if (len < 4 || len > sizeof(buf)) {
        tftp_send_error(client->sock, 4, "Invalid DATA packet length");
        return -1;
    }

    opcode = ((unsigned char)buf[0] << 8) | (unsigned char)buf[1];
    block = ((unsigned char)buf[2] << 8) | (unsigned char)buf[3];
	if (opcode != OP_DATA) {
		printf("[TQFTP] Expected DATA opcode, got %d\n", opcode);
		tftp_send_error(client->sock, 4, "Expected DATA opcode");
		return -1;
	}

	payload = len - 4;

	ret = tqftp_wrq_block_sequence(client->block, block, &next_block);
	if (ret == 0) {
		/* Duplicate DATA: ACK it again without writing the payload twice. */
		ret = tftp_send_ack(client->sock, block);
		return ret < 0 ? -1 : 1;
	}
	if (ret < 0) {
		printf("[TQFTP] Out-of-sequence WRQ DATA block %u\n",
		       (unsigned int)block);
		tftp_send_error(client->sock, 4, "Out-of-sequence DATA block");
		return -1;
	}

	{
		const char *data = buf + 4;
		size_t remaining = payload;

		while (remaining) {
			ssize_t written = write(client->write.fd, data, remaining);
			if (written < 0 && errno == EINTR)
				continue;
			if (written <= 0) {
				printf("[TQFTP] failed to write data\n");
				return -1;
			}
			data += written;
			remaining -= written;
		}
	}

	client->block = next_block;
	if (payload < 512 && translate_write_commit(&client->write) < 0) {
		printf("[TQFTP] failed to publish completed WRQ: %s\n", strerror(errno));
		tftp_send_error(client->sock, 3, "unable to commit received file");
		return -1;
	}
	ret = tftp_send_ack(client->sock, block);
	if (ret < 0) {
		printf("[TQFTP] failed to send ACK for block %u\n", (unsigned int)block);
		return -1;
	}

	return payload == 512 ? 1 : 0;
}

static void client_close_and_free(struct tftp_client *client)
{
	list_del(&client->node);
	close(client->sock);
	if (client->fd >= 0)
		close(client->fd);
	translate_write_abort(&client->write);
	free(client);
}

int main(int argc __unused, char **argv __unused)
{
	struct tftp_client *client;
	struct tftp_client *next;
	struct sockaddr_qrtr sq;
	struct qrtr_packet pkt;
	socklen_t sl;
	ssize_t len;
	char buf[4096];
	fd_set rfds;
	int nfds;
	int opcode;
	int ret;
	int fd;

	fd = qrtr_open(0);
	if (fd < 0) {
		fprintf(stderr, "failed to open qrtr socket\n");
		exit(1);
	}
	if (fd >= FD_SETSIZE) {
		fprintf(stderr, "QRTR socket exceeds select() descriptor limit\n");
		close(fd);
		exit(1);
	}

	ret = qrtr_publish(fd, 4096, 1, 0);
	if (ret < 0) {
		fprintf(stderr, "failed to publish service registry service\n");
		exit(1);
	}

	for (;;) {
		FD_ZERO(&rfds);
		FD_SET(fd, &rfds);
		nfds = fd;

		list_for_each_entry(client, &writers, node) {
			FD_SET(client->sock, &rfds);
			nfds = MAX(nfds, client->sock);
		}

		list_for_each_entry(client, &readers, node) {
			FD_SET(client->sock, &rfds);
			nfds = MAX(nfds, client->sock);
		}

		ret = select(nfds + 1, &rfds, NULL, NULL, NULL);
		if (ret < 0) {
			if (errno == EINTR) {
				continue;
			} else {
				fprintf(stderr, "select failed\n");
				break;
			}
		}

		list_for_each_entry_safe(client, next, &writers, node) {
			if (FD_ISSET(client->sock, &rfds)) {
				ret = handle_writer(client);
				if (ret <= 0)
					client_close_and_free(client);
			}
		}

		list_for_each_entry_safe(client, next, &readers, node) {
			if (FD_ISSET(client->sock, &rfds)) {
				ret = handle_reader(client);
				if (ret <= 0)
					client_close_and_free(client);
			}
		}

		if (FD_ISSET(fd, &rfds)) {
			sl = sizeof(sq);
			len = recvfrom(fd, buf, sizeof(buf), MSG_TRUNC, (void *)&sq, &sl);
			if (len < 0) {
				ret = -errno;
				if (ret != -ENETRESET)
					fprintf(stderr, "[TQFTP] recvfrom failed: %d\n", ret);
				return ret;
			}

			if (len > sizeof(buf)) {
				fprintf(stderr, "[TQFTP] oversized control datagram rejected\n");
				continue;
			}

			/* Ignore control messages */
			if (sq.sq_port == QRTR_PORT_CTRL) {
				ret = qrtr_decode(&pkt, buf, len, &sq);
				if (ret < 0) {
					fprintf(stderr, "[TQFTP] unable to decode qrtr packet\n");
					return ret;
				}

				switch (pkt.type) {
				case QRTR_TYPE_BYE:
					list_for_each_entry_safe(client, next, &writers, node) {
						if (client->sq.sq_node == sq.sq_node)
							client_close_and_free(client);
					}
					list_for_each_entry_safe(client, next, &readers, node) {
						if (client->sq.sq_node == sq.sq_node)
							client_close_and_free(client);
					}
					break;
				case QRTR_TYPE_DEL_CLIENT:
					list_for_each_entry_safe(client, next, &writers, node) {
						if (client->sq.sq_node == sq.sq_node &&
						    client->sq.sq_port == sq.sq_port)
							client_close_and_free(client);
					}
					list_for_each_entry_safe(client, next, &readers, node) {
						if (client->sq.sq_node == sq.sq_node &&
						    client->sq.sq_port == sq.sq_port)
							client_close_and_free(client);
					}
					break;
				}
			} else {
				if (len < 2)
					continue;

				opcode = buf[0] << 8 | buf[1];
				switch (opcode) {
				case OP_RRQ:
					handle_rrq(buf, len, &sq);
					break;
				case OP_WRQ:
					// printf("[TQFTP] write\n");
					handle_wrq(buf, len, &sq);
					break;
				default:
					printf("[TQFTP] unhandled op %d\n", opcode);
					break;
				}
			}
		}
	}

	close(fd);

	return 0;
}
