#define _POSIX_C_SOURCE 200809L
#define _FILE_OFFSET_BITS 64
#include <errno.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#define SECTOR_SIZE 512U
#define BACKUP_HEADER_OFFSET 512U
#define SECONDARY_HEADER_OFFSET 1024U
#define PARTITION_ARRAY_OFFSET 1536U
#define GPT_HEADER_MIN_SIZE 92U
#define GPT_HEADER_MAX_SIZE SECTOR_SIZE
#define MAX_PARTITION_ARRAY_SIZE (16U * 1024U * 1024U)

static uint32_t read_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t read_le64(const uint8_t *p) {
    return (uint64_t)read_le32(p) | ((uint64_t)read_le32(p + 4) << 32);
}

static uint32_t crc32_ieee(const uint8_t *data, size_t length) {
    uint32_t crc = UINT32_C(0xffffffff);
    for (size_t i = 0; i < length; ++i) {
        crc ^= data[i];
        for (unsigned bit = 0; bit < 8; ++bit) {
            const uint32_t mask = (uint32_t)-(int32_t)(crc & 1U);
            crc = (crc >> 1) ^ (UINT32_C(0xedb88320) & mask);
        }
    }
    return ~crc;
}

struct partition_range {
    uint64_t first;
    uint64_t last;
    uint8_t unique_guid[16];
};

static int compare_ranges(const void *left, const void *right) {
    const struct partition_range *a = left;
    const struct partition_range *b = right;
    if (a->first < b->first) return -1;
    if (a->first > b->first) return 1;
    if (a->last < b->last) return -1;
    if (a->last > b->last) return 1;
    return 0;
}

static int compare_unique_guids(const void *left, const void *right) {
    const struct partition_range *a = left;
    const struct partition_range *b = right;
    return memcmp(a->unique_guid, b->unique_guid, sizeof(a->unique_guid));
}

static int guid_is_zero(const uint8_t *guid) {
    static const uint8_t zero[16] = {0};
    return memcmp(guid, zero, sizeof(zero)) == 0;
}

static int validate_partition_entries(const uint8_t *entries, uint32_t count,
                                      uint32_t entry_size, uint64_t first_usable,
                                      uint64_t last_usable) {
    struct partition_range *ranges;
    uint32_t used = 0;

    ranges = calloc(count, sizeof(*ranges));
    if (ranges == NULL) {
        fprintf(stderr, "Cannot allocate partition range validation buffer\\n");
        return 0;
    }

    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t *entry = entries + (size_t)i * entry_size;
        if (guid_is_zero(entry)) {
            /* GPT defines the remaining fields of an unused entry as ignored. */
            continue;
        }

        const uint64_t first = read_le64(entry + 32);
        const uint64_t last = read_le64(entry + 40);
        if (guid_is_zero(entry + 16) || first < first_usable ||
            first > last || last > last_usable) {
            fprintf(stderr, "GPT entry %" PRIu32 " has invalid GUID or LBA range\\n", i + 1);
            free(ranges);
            return 0;
        }
        ranges[used].first = first;
        ranges[used].last = last;
        memcpy(ranges[used].unique_guid, entry + 16, sizeof(ranges[used].unique_guid));
        ++used;
    }

    qsort(ranges, used, sizeof(*ranges), compare_ranges);
    for (uint32_t i = 1; i < used; ++i) {
        if (ranges[i].first <= ranges[i - 1].last) {
            fprintf(stderr, "GPT partition entries overlap\\n");
            free(ranges);
            return 0;
        }
    }

    qsort(ranges, used, sizeof(*ranges), compare_unique_guids);
    for (uint32_t i = 1; i < used; ++i) {
        if (memcmp(ranges[i - 1].unique_guid, ranges[i].unique_guid,
                   sizeof(ranges[i].unique_guid)) == 0) {
            fprintf(stderr, "GPT partition unique GUIDs are duplicated\\n");
            free(ranges);
            return 0;
        }
    }
    free(ranges);
    return 1;
}

static int read_exact(FILE *file, uint64_t offset, void *buffer, size_t length) {
    if (offset > (uint64_t)INT64_MAX || fseeko(file, (off_t)offset, SEEK_SET) != 0) {
        return 0;
    }
    return fread(buffer, 1, length, file) == length;
}

static int validate_header(const uint8_t *header, const char *label,
                           uint64_t *current_lba, uint64_t *backup_lba,
                           uint64_t *first_usable, uint64_t *last_usable,
                           uint32_t *entry_count, uint32_t *entry_size,
                           uint32_t *entries_crc, uint32_t *header_size_out,
                           uint64_t *entries_lba) {
    uint8_t copy[GPT_HEADER_MAX_SIZE];
    const uint32_t revision = read_le32(header + 8);
    const uint32_t header_size = read_le32(header + 12);
    const uint32_t stored_crc = read_le32(header + 16);

    if (memcmp(header, "EFI PART", 8) != 0) {
        fprintf(stderr, "%s GPT signature is invalid\n", label);
        return 0;
    }
    if (revision != UINT32_C(0x00010000) || read_le32(header + 20) != 0) {
        fprintf(stderr, "%s GPT revision or reserved field is invalid\n", label);
        return 0;
    }
    if (header_size < GPT_HEADER_MIN_SIZE || header_size > GPT_HEADER_MAX_SIZE) {
        fprintf(stderr, "%s GPT header size is invalid: %" PRIu32 "\n", label, header_size);
        return 0;
    }
    memcpy(copy, header, header_size);
    memset(copy + 16, 0, 4);
    if (crc32_ieee(copy, header_size) != stored_crc) {
        fprintf(stderr, "%s GPT header CRC mismatch\n", label);
        return 0;
    }

    *current_lba = read_le64(header + 24);
    *backup_lba = read_le64(header + 32);
    *first_usable = read_le64(header + 40);
    *last_usable = read_le64(header + 48);
    *entry_count = read_le32(header + 80);
    *entry_size = read_le32(header + 84);
    *entries_crc = read_le32(header + 88);
    *header_size_out = header_size;
    *entries_lba = read_le64(header + 72);
    return 1;
}

int main(int argc, char **argv) {
    FILE *file;
    struct stat st;
    uint8_t mbr[SECTOR_SIZE], primary[SECTOR_SIZE], secondary[SECTOR_SIZE];
    uint8_t *entries = NULL;
    uint64_t p_current, p_backup, p_first, p_last, p_entries_lba;
    uint64_t s_current, s_backup, s_first, s_last, s_entries_lba;
    uint32_t p_count, p_size, p_crc, p_header_size, s_count, s_size, s_crc, s_header_size;
    uint64_t entries_bytes, entry_sectors, expected_size;
    int result = EXIT_FAILURE;

    if (argc != 2) {
        fprintf(stderr, "Usage: %s <sgdisk-backup-file>\n", argv[0]);
        return EXIT_FAILURE;
    }
    file = fopen(argv[1], "rb");
    if (file == NULL) {
        fprintf(stderr, "Cannot open backup: %s\n", strerror(errno));
        return EXIT_FAILURE;
    }
    if (fstat(fileno(file), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < PARTITION_ARRAY_OFFSET) {
        fprintf(stderr, "Backup is not a regular, sufficiently large file\n");
        goto done;
    }
    if (!read_exact(file, 0, mbr, sizeof(mbr)) ||
        !read_exact(file, BACKUP_HEADER_OFFSET, primary, sizeof(primary)) ||
        !read_exact(file, SECONDARY_HEADER_OFFSET, secondary, sizeof(secondary))) {
        fprintf(stderr, "Backup is truncated\n");
        goto done;
    }
    if (mbr[510] != 0x55 || mbr[511] != 0xaa) {
        fprintf(stderr, "Protective MBR signature is invalid\n");
        goto done;
    }
    /* Require exactly one protective 0xEE entry starting at LBA 1. */
    const uint64_t backup_lba_from_secondary = read_le64(secondary + 24);
    const uint32_t expected_protective_size =
        backup_lba_from_secondary < UINT32_MAX
            ? (uint32_t)backup_lba_from_secondary : UINT32_MAX;
    if (mbr[446] != 0 || mbr[446 + 4] != 0xee ||
        read_le32(mbr + 446 + 8) != 1U ||
        read_le32(mbr + 446 + 12) != expected_protective_size ||
        memcmp(mbr + 462, (uint8_t[48]){0}, 48) != 0) {
        fprintf(stderr, "Protective MBR partition entries are invalid\n");
        goto done;
    }

    if (!validate_header(primary, "Primary", &p_current, &p_backup, &p_first, &p_last,
                         &p_count, &p_size, &p_crc, &p_header_size, &p_entries_lba) ||
        !validate_header(secondary, "Secondary", &s_current, &s_backup, &s_first, &s_last,
                         &s_count, &s_size, &s_crc, &s_header_size, &s_entries_lba)) {
        goto done;
    }

    if (p_count == 0 || p_size < 128 || (p_size % 8) != 0 ||
        (uint64_t)p_count > UINT64_MAX / (uint64_t)p_size) {
        fprintf(stderr, "GPT partition entry geometry is invalid\n");
        goto done;
    }
    entries_bytes = (uint64_t)p_count * (uint64_t)p_size;
    if (entries_bytes > MAX_PARTITION_ARRAY_SIZE ||
        entries_bytes > UINT64_MAX - PARTITION_ARRAY_OFFSET) {
        fprintf(stderr, "GPT partition array is unreasonably large\n");
        goto done;
    }
    entry_sectors = (entries_bytes + (SECTOR_SIZE - 1U)) / SECTOR_SIZE;
    expected_size = PARTITION_ARRAY_OFFSET + entries_bytes;
    if ((uint64_t)st.st_size != expected_size) {
        fprintf(stderr, "Backup size mismatch: expected=%" PRIu64 " actual=%" PRIu64 "\n",
                expected_size, (uint64_t)st.st_size);
        goto done;
    }
    if (p_current != 1 || s_backup != 1 || p_backup != s_current ||
        p_first != s_first || p_last != s_last || p_count != s_count ||
        p_size != s_size || p_crc != s_crc || p_header_size != s_header_size ||
        p_entries_lba != 2U || s_current <= entry_sectors + 1U ||
        s_entries_lba != s_current - entry_sectors || p_backup < entry_sectors + 2U ||
        memcmp(primary + 56, secondary + 56, 16) != 0 || guid_is_zero(primary + 56) ||
        p_first < p_entries_lba + entry_sectors || p_first > p_last || p_last >= s_entries_lba) {
        fprintf(stderr, "Primary and secondary GPT metadata are inconsistent\n");
        goto done;
    }

    entries = malloc((size_t)entries_bytes);
    if (entries == NULL) {
        fprintf(stderr, "Cannot allocate GPT partition array\n");
        goto done;
    }
    if (!read_exact(file, PARTITION_ARRAY_OFFSET, entries, (size_t)entries_bytes)) {
        fprintf(stderr, "Cannot read GPT partition array\n");
        goto done;
    }
    if (crc32_ieee(entries, (size_t)entries_bytes) != p_crc) {
        fprintf(stderr, "GPT partition array CRC mismatch\n");
        goto done;
    }

    if (!validate_partition_entries(entries, p_count, p_size, p_first, p_last)) {
        goto done;
    }

    printf("GPT backup integrity OK: bytes=%" PRIu64 " entries=%" PRIu32
           " entry_size=%" PRIu32 " original_backup_lba=%" PRIu64 "\n",
           expected_size, p_count, p_size, p_backup);
    result = EXIT_SUCCESS;

done:
    free(entries);
    fclose(file);
    return result;
}
