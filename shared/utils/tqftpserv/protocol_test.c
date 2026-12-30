#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "protocol.h"

static void test_uint_options(void)
{
    size_t value = 99;

    assert(tqftp_parse_uint_option("8", &value, 8, 4092) == 0);
    assert(value == 8);
    assert(tqftp_parse_uint_option("4092", &value, 8, 4092) == 0);
    assert(value == 4092);
    assert(tqftp_parse_uint_option("0", &value, 0, 100) == 0);
    assert(value == 0);
    assert(tqftp_parse_uint_option("0007", &value, 1, 10) == 0);
    assert(value == 7);

    assert(tqftp_parse_uint_option(NULL, &value, 0, 10) < 0);
    assert(tqftp_parse_uint_option("", &value, 0, 10) < 0);
    assert(tqftp_parse_uint_option("-1", &value, 0, 10) < 0);
    assert(tqftp_parse_uint_option("+1", &value, 0, 10) < 0);
    assert(tqftp_parse_uint_option(" 1", &value, 0, 10) < 0);
    assert(tqftp_parse_uint_option("1 ", &value, 0, 10) < 0);
    assert(tqftp_parse_uint_option("1x", &value, 0, 10) < 0);
    assert(tqftp_parse_uint_option("18446744073709551616", &value, 0, SIZE_MAX) < 0);
    assert(tqftp_parse_uint_option("7", &value, 8, 10) < 0);
    assert(tqftp_parse_uint_option("11", &value, 1, 10) < 0);
    assert(tqftp_parse_uint_option("1", &value, 2, 1) < 0);
}

static void test_packet_strings(void)
{
    const char packet[] = { 'f', 'i', 'l', 'e', '\0', 'o', 'c', 't', 'e', 't', '\0' };
    const char empty[] = { '\0', 'x' };
    const char unterminated[] = { 'n', 'o', 'n', 'u', 'l' };
    const char *cursor;
    const char *value;

    cursor = packet;
    assert(tqftp_packet_string(&cursor, packet + sizeof(packet), &value) == 0);
    assert(strcmp(value, "file") == 0);
    assert(cursor == packet + 5);
    assert(tqftp_packet_string(&cursor, packet + sizeof(packet), &value) == 0);
    assert(strcmp(value, "octet") == 0);
    assert(cursor == packet + sizeof(packet));

    cursor = empty;
    assert(tqftp_packet_string(&cursor, empty + sizeof(empty), &value) < 0);

    cursor = unterminated;
    assert(tqftp_packet_string(&cursor, unterminated + sizeof(unterminated), &value) < 0);

    cursor = packet + sizeof(packet);
    assert(tqftp_packet_string(&cursor, packet + sizeof(packet), &value) < 0);

    assert(tqftp_packet_string(NULL, packet + sizeof(packet), &value) < 0);
}

int main(void)
{
    test_uint_options();
    test_packet_strings();
    puts("TQFTP protocol parser tests: PASS");
    return 0;
}
