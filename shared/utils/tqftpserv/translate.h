#ifndef __TRANSLATE_H__
#define __TRANSLATE_H__

#include <limits.h>

#ifndef NAME_MAX
#define NAME_MAX 255
#endif

struct translate_write {
	int dirfd;
	int fd;
	char temp_name[NAME_MAX + 1];
	char target_name[NAME_MAX + 1];
};

int translate_open(const char *path, int flags);
int translate_write_begin(const char *path, struct translate_write *write);
int translate_write_commit(struct translate_write *write);
void translate_write_abort(struct translate_write *write);

#endif
