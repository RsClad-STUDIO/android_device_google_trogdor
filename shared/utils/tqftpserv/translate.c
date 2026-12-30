/*
 * Copyright (c) 2019, Linaro Ltd.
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
#include <sys/stat.h>
#include <sys/types.h>
#include <dirent.h>
#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "translate.h"

#define READONLY_PATH	"/readonly/firmware/image/"
#define READWRITE_PATH	"/readwrite/"

/* Reject absolute paths, empty components, and dot components. */
static int valid_relative_path(const char *path)
{
	const char *p = path;

	if (!path || !*path || *path == '/' || strnlen(path, PATH_MAX) >= PATH_MAX)
		return 0;

	while (*p) {
		const char *start = p;
		size_t length;

		while (*p && *p != '/')
			p++;
		length = p - start;
		if (!length || (length == 1 && start[0] == '.') ||
		    (length == 2 && start[0] == '.' && start[1] == '.'))
			return 0;
		if (*p == '/') {
			p++;
			if (!*p)
				return 0;
		}
	}

	return 1;
}

/* Walk each directory with O_NOFOLLOW so no component can escape via symlink. */
static int openat_beneath(int base, const char *path, int flags, mode_t mode)
{
	char *copy, *component, *slash;
	int dir, next, fd;

	if (!valid_relative_path(path)) {
		errno = EINVAL;
		return -1;
	}

	copy = strdup(path);
	if (!copy)
		return -1;
	dir = dup(base);
	if (dir < 0) {
		free(copy);
		return -1;
	}

	component = copy;
	for (;;) {
		slash = strchr(component, '/');
		if (slash)
			*slash = '\0';

		if (slash) {
			next = openat(dir, component,
				      O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
			close(dir);
			if (next < 0) {
				free(copy);
				return -1;
			}
			dir = next;
			component = slash + 1;
		} else {
			fd = openat(dir, component, flags | O_NOFOLLOW | O_CLOEXEC,
				    mode);
			close(dir);
			free(copy);
			return fd;
		}
	}
}

#ifndef ANDROID
#define FIRMWARE_BASE	"/lib/firmware/"
#define TQFTPSERV_TMP	"/tmp/tqftpserv"
#else
#define FIRMWARE_BASE	"/vendor/firmware/"
#define TQFTPSERV_TMP	"/data/vendor/tmp/tqftpserv"
#endif

/**
 * translate_readonly() - open "file" residing with remoteproc firmware
 * @file:	file requested, stripped of "/readonly/image/" prefix
 *
 * It is assumed that readonly files requested by the client reside under
 * the vendor firmware directory alongside their associated remoteproc image.
 * This function scans /sys/class/remoteproc, validates each firmware path,
 * and resolves the requested file beneath the vendor firmware directory
 * without following symlinks in the firmware path.
 *
 * As these files are readonly, it's not possible to pass flags to open(2).
 *
 * Return: opened fd on success, -1 otherwise
 */
static int translate_readonly(const char *file)
{
	char firmware_value[PATH_MAX];
	char firmware_attr[32];
	char path[PATH_MAX];
	struct dirent *de;
	int firmware_fd;
	DIR *class_dir;
	int class_fd;
	int firmware_base_fd = -1;
	ssize_t n;
	int fd = -1;

	class_fd = open("/sys/class/remoteproc", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (class_fd < 0) {
		warn("failed to open remoteproc class");
		return -1;
	}

	firmware_base_fd = open(FIRMWARE_BASE,
				O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (firmware_base_fd < 0) {
		warn("failed to open firmware base");
		close(class_fd);
		return -1;
	}

	class_dir = fdopendir(class_fd);
	if (!class_dir) {
		warn("failed to opendir");
		goto close_class;
	}
	class_fd = -1; /* fdopendir() owns the descriptor after success. */

	while ((de = readdir(class_dir)) != NULL) {
		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
			continue;

		if (strlen(de->d_name) + sizeof("/firmware") > sizeof(firmware_attr))
			continue;
		strcpy(firmware_attr, de->d_name);
		strcat(firmware_attr, "/firmware");

		firmware_fd = openat(dirfd(class_dir), firmware_attr, O_RDONLY);
		if (firmware_fd < 0)
			continue;

		n = read(firmware_fd, firmware_value, sizeof(firmware_value));
		close(firmware_fd);
		if (n < 0 || (size_t)n >= sizeof(firmware_value))
			continue;
		firmware_value[n] = '\0';

		/* sysfs may append a newline; remove it before path validation. */
		firmware_value[strcspn(firmware_value, "\r\n")] = '\0';
		if (!valid_relative_path(firmware_value))
			continue;

		{
			char *slash = strrchr(firmware_value, '/');
			int path_len;

			if (slash) {
				*slash = '\0';
				if (!valid_relative_path(firmware_value))
					continue;
				path_len = snprintf(path, sizeof(path), "%s/%s",
						    firmware_value, file);
			} else {
				path_len = snprintf(path, sizeof(path), "%s", file);
			}
			if (path_len < 0 || (size_t)path_len >= sizeof(path))
				continue;
		}

		fd = openat_beneath(firmware_base_fd, path, O_RDONLY, 0);
		if (fd >= 0)
			break;

		if (errno != ENOENT)
			warn("failed to open firmware-relative path %s", path);
	}

	closedir(class_dir);

close_class:
	if (class_fd >= 0)
		close(class_fd);
	if (firmware_base_fd >= 0)
		close(firmware_base_fd);

	return fd;
}

/**
 * translate_readwrite() - open "file" from a temporary directory
 * @file:	relative path of the requested file, with /readwrite/ stripped
 * @flags:	flags to be passed to open(2)
 *
 * Return: opened fd on success, -1 otherwise
 */
static int translate_readwrite(const char *file, int flags)
{
	int base;
	int ret;
	int fd;

	ret = mkdir(TQFTPSERV_TMP, 0700);
	if (ret < 0 && errno != EEXIST) {
		warn("failed to create temporary tqftpserv directory");
		return -1;
	}

	base = open(TQFTPSERV_TMP, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (base < 0) {
		warn("failed top open temporary tqftpserv directory");
		return -1;
	}

	fd = openat_beneath(base, file, flags, 0600);
	close(base);
	if (fd < 0)
		warn("failed to open %s", file);

	return fd;
}

/**
 * translate_open() - open file after translating path
 *

 * Strips /readonly/firmware/image and search among remoteproc firmware.
 * Replaces /readwrite with a temporary directory.

 */
int translate_open(const char *path, int flags)
{
	if (!strncmp(path, READONLY_PATH, strlen(READONLY_PATH))) {
		const char *relative = path + strlen(READONLY_PATH);
		if (!valid_relative_path(relative)) {
			errno = EINVAL;
			return -1;
		}
		return translate_readonly(relative);
	} else if (!strncmp(path, READWRITE_PATH, strlen(READWRITE_PATH))) {
		return translate_readwrite(path + strlen(READWRITE_PATH), flags);
	}

	fprintf(stderr, "invalid path %s, rejecting\n", path);
	errno = ENOENT;
	return -1;
}
