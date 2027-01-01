/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Fixed init entry point for the userdata expansion shell script.
 * The SELinux transition is attached to this small executable, not /system/bin/sh.
 */
#include <errno.h>
#include <stdio.h>
#include <unistd.h>

int main(void)
{
    char *const args[] = {
        "/system/bin/sh",
        "/system_ext/bin/expand_userdata.sh",
        NULL,
    };

    execv(args[0], args);
    perror("execv expand_userdata.sh");
    return 127;
}
