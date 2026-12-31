#define _GNU_SOURCE
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "translate.h"

static void write_all(int fd, const char *data, size_t length)
{
	while (length) {
		ssize_t written = write(fd, data, length);

		if (written < 0 && errno == EINTR)
			continue;
		assert(written > 0);
		data += written;
		length -= (size_t)written;
	}
}

static void expect_file(const char *path, const char *expected)
{
	char buffer[128];
	FILE *file = fopen(path, "rb");
	size_t length = strlen(expected);

	assert(file);
	assert(fread(buffer, 1, sizeof(buffer), file) == length);
	assert(memcmp(buffer, expected, length) == 0);
	assert(fgetc(file) == EOF);
	assert(fclose(file) == 0);
}

static void test_atomic_write(const char *tmpdir)
{
	struct translate_write write_tx;
	char path[PATH_MAX];

	assert(snprintf(path, sizeof(path), "%s/state.bin", tmpdir) > 0);

	/* Establish the pre-existing file through the same publication path. */
	assert(translate_write_begin("/readwrite/state.bin", &write_tx) == 0);
	write_all(write_tx.fd, "old-content", 11);
	assert(translate_write_commit(&write_tx) == 0);
	expect_file(path, "old-content");

	/* An interrupted transfer must leave the previous file untouched. */
	assert(translate_write_begin("/readwrite/state.bin", &write_tx) == 0);
	write_all(write_tx.fd, "partial", 7);
	translate_write_abort(&write_tx);
	expect_file(path, "old-content");

	/* A completed shorter transfer replaces the file without stale tail data. */
	assert(translate_write_begin("/readwrite/state.bin", &write_tx) == 0);
	write_all(write_tx.fd, "new", 3);
	assert(translate_write_commit(&write_tx) == 0);
	expect_file(path, "new");

	/* An interrupted first transfer must not expose a partial destination. */
	assert(translate_write_begin("/readwrite/new.bin", &write_tx) == 0);
	write_all(write_tx.fd, "partial-new", 11);
	translate_write_abort(&write_tx);
	assert(snprintf(path, sizeof(path), "%s/new.bin", tmpdir) > 0);
	assert(access(path, F_OK) < 0);
}

static void test_path_rejection(const char *tmpdir, const char *outside)
{
	struct translate_write write_tx;
	char linkpath[PATH_MAX];
	char escaped[PATH_MAX];

	assert(snprintf(linkpath, sizeof(linkpath), "%s/link", tmpdir) > 0);
	assert(snprintf(escaped, sizeof(escaped), "%s/escaped", outside) > 0);
	assert(symlink(outside, linkpath) == 0);
	assert(translate_write_begin("/readwrite/link/escaped", &write_tx) < 0);
	assert(access(escaped, F_OK) < 0);
	assert(translate_write_begin("/readwrite/../escaped", &write_tx) < 0);
	assert(translate_write_begin("/readwrite//bad", &write_tx) < 0);
}

static void test_no_temporary_files(const char *tmpdir)
{
	DIR *dir = opendir(tmpdir);
	struct dirent *entry;

	assert(dir);
	while ((entry = readdir(dir)) != NULL)
		assert(strncmp(entry->d_name, ".tqftpserv.", 11) != 0);
	assert(closedir(dir) == 0);
}

int main(void)
{
	char root[] = "/tmp/tqftpserv-write-test.XXXXXX";
	char tmpdir[PATH_MAX];
	char outside[PATH_MAX];
	char path[PATH_MAX];

	assert(mkdtemp(root));
	assert(snprintf(tmpdir, sizeof(tmpdir), "%s/tqftpserv", root) > 0);
	assert(snprintf(outside, sizeof(outside), "%s/outside", root) > 0);
	assert(mkdir(outside, 0700) == 0);
	assert(setenv("TQFTPSERV_TMP", tmpdir, 1) == 0);

	test_atomic_write(tmpdir);
	test_path_rejection(tmpdir, outside);
	test_no_temporary_files(tmpdir);

	assert(snprintf(path, sizeof(path), "%s/state.bin", tmpdir) > 0);
	assert(unlink(path) == 0);
	assert(snprintf(path, sizeof(path), "%s/link", tmpdir) > 0);
	assert(unlink(path) == 0);
	assert(rmdir(tmpdir) == 0);
	assert(rmdir(outside) == 0);
	assert(rmdir(root) == 0);

	puts("TQFTP write transaction tests: PASS");
	return 0;
}
