/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Narrow privileged endpoint for resizing userdata partition 5 in the
 * currently mounted Trogdor storage layout. It accepts no device path,
 * partition number, ioctl number, or arbitrary command from its client.
 */
#include <cutils/sockets.h>

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/blkpg.h>
#include <linux/fs.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/time.h>
#include <unistd.h>

#include <string>

namespace {
constexpr char kSocketName[] = "userdata_gpt";
constexpr char kExpectedPeer[] = "u:r:expand_userdata:s0";
constexpr char kMetadataAlias[] = "/dev/block/by-name/metadata";
constexpr char kUserdataAlias[] = "/dev/block/by-name/userdata";
constexpr size_t kMaxRequest = 128;

bool WriteAll(int fd, const char* data, size_t length) {
    size_t offset = 0;
    while (offset < length) {
        const ssize_t count = write(fd, data + offset, length - offset);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return false;
        offset += static_cast<size_t>(count);
    }
    return true;
}

bool ReadLine(int fd, std::string* line) {
    if (line == nullptr) return false;
    line->clear();
    while (line->size() < kMaxRequest) {
        char byte = 0;
        const ssize_t count = read(fd, &byte, 1);
        if (count < 0 && errno == EINTR) continue;
        if (count != 1) return false;
        if (byte == '\n') return true;
        if (byte == '\r' || byte == '\0') return false;
        line->push_back(byte);
    }
    return false;
}

bool ParseU64(const std::string& text, uint64_t* value) {
    if (value == nullptr || text.empty()) return false;
    for (const unsigned char c : text) {
        if (c < '0' || c > '9') return false;
    }
    errno = 0;
    char* end = nullptr;
    const unsigned long long parsed = strtoull(text.c_str(), &end, 10);
    if (errno != 0 || end == text.c_str() || *end != '\0') return false;
    *value = static_cast<uint64_t>(parsed);
    return true;
}

bool IsWholeDiskName(const std::string& name) {
    if (name.empty() || name.find('/') != std::string::npos) return false;
    if (name.compare(0, 6, "mmcblk") == 0) {
        const std::string digits = name.substr(6);
        return !digits.empty() && digits.size() <= 2 &&
               digits.find_first_not_of("0123456789") == std::string::npos;
    }
    if (name.compare(0, 4, "nvme") == 0) {
        size_t pos = 4;
        const size_t controller = pos;
        while (pos < name.size() && name[pos] >= '0' && name[pos] <= '9') ++pos;
        if (pos == controller || pos >= name.size() || name[pos++] != 'n') return false;
        const size_t ns = pos;
        while (pos < name.size() && name[pos] >= '0' && name[pos] <= '9') ++pos;
        return pos == name.size() && pos > ns;
    }
    return name.size() == 3 && name.compare(0, 2, "sd") == 0 &&
           name[2] >= 'a' && name[2] <= 'z';
}

bool SysfsPath(dev_t device, std::string* result) {
    if (result == nullptr) return false;
    char path[PATH_MAX];
    const int length = snprintf(path, sizeof(path), "/sys/dev/block/%u:%u",
                                major(device), minor(device));
    if (length < 0 || static_cast<size_t>(length) >= sizeof(path)) return false;
    char resolved[PATH_MAX];
    if (realpath(path, resolved) == nullptr) return false;
    *result = resolved;
    return true;
}

bool ReadSysfsNumber(const std::string& path, uint64_t* value) {
    if (value == nullptr) return false;
    const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return false;
    char buffer[32] = {};
    const ssize_t count = read(fd, buffer, sizeof(buffer) - 1);
    close(fd);
    if (count <= 0 || static_cast<size_t>(count) >= sizeof(buffer) - 1) return false;
    buffer[count] = '\0';
    std::string text(buffer);
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r' ||
                             text.back() == ' ' || text.back() == '\t')) {
        text.pop_back();
    }
    return ParseU64(text, value);
}

bool ResolveActiveDisk(std::string* diskPath, dev_t* diskDevice,
                       uint64_t* userdataStart, uint64_t* userdataSize,
                       uint64_t* totalDiskSize) {
    struct stat metadataStat {};
    struct stat userdataStat {};
    if (diskPath == nullptr || diskDevice == nullptr || userdataStart == nullptr ||
        userdataSize == nullptr || totalDiskSize == nullptr) return false;

    if (stat(kMetadataAlias, &metadataStat) != 0 ||
        stat(kUserdataAlias, &userdataStat) != 0 ||
        !S_ISBLK(metadataStat.st_mode) || !S_ISBLK(userdataStat.st_mode)) return false;

    std::string metadataSysfs, userdataSysfs;
    if (!SysfsPath(metadataStat.st_rdev, &metadataSysfs) ||
        !SysfsPath(userdataStat.st_rdev, &userdataSysfs)) return false;

    const size_t userdataSlash = userdataSysfs.find_last_of('/');
    const size_t metadataSlash = metadataSysfs.find_last_of('/');
    if (userdataSlash == std::string::npos || metadataSlash == std::string::npos ||
        userdataSlash == 0 || metadataSlash == 0 ||
        userdataSysfs.substr(0, userdataSlash) != metadataSysfs.substr(0, metadataSlash)) {
        return false;
    }

    const size_t parentSlash = userdataSysfs.find_last_of('/', userdataSlash - 1);
    if (parentSlash == std::string::npos || parentSlash + 1 >= userdataSlash)
        return false;
    const std::string diskName =
            userdataSysfs.substr(parentSlash + 1, userdataSlash - parentSlash - 1);
    if (!IsWholeDiskName(diskName)) return false;

    uint64_t partitionNumber = 0;
    const std::string userdataDirectory = userdataSysfs.substr(0, userdataSlash);
    if (!ReadSysfsNumber(userdataSysfs + "/partition", &partitionNumber) ||
        partitionNumber != 5 ||
        !ReadSysfsNumber(userdataSysfs + "/start", userdataStart) ||
        !ReadSysfsNumber(userdataSysfs + "/size", userdataSize) ||
        !ReadSysfsNumber(userdataDirectory + "/size", totalDiskSize)) return false;

    const std::string candidate = "/dev/block/" + diskName;
    struct stat diskStat {};
    if (stat(candidate.c_str(), &diskStat) != 0 || !S_ISBLK(diskStat.st_mode)) return false;

    std::string diskSysfs;
    if (!SysfsPath(diskStat.st_rdev, &diskSysfs) || diskSysfs != userdataDirectory)
        return false;

    if (*userdataStart == 0 || *userdataSize == 0 || *totalDiskSize == 0 ||
        *userdataStart >= *totalDiskSize ||
        *userdataSize > *totalDiskSize - *userdataStart) return false;

    *diskPath = candidate;
    *diskDevice = diskStat.st_rdev;
    return true;
}

bool IsTrustedPeer(int fd) {
    struct ucred credentials {};
    socklen_t credentialsSize = sizeof(credentials);
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &credentials,
                   &credentialsSize) != 0 || credentials.uid != 0) return false;

    char context[256] = {};
    socklen_t contextSize = sizeof(context);
    if (getsockopt(fd, SOL_SOCKET, SO_PEERSEC, context, &contextSize) != 0)
        return false;
    const size_t length = strnlen(context, contextSize < sizeof(context)
                                                  ? contextSize : sizeof(context));
    return std::string(context, length) == kExpectedPeer;
}

bool HandleRequest(int fd) {
    std::string request;
    if (!IsTrustedPeer(fd) || !ReadLine(fd, &request)) return false;

    const size_t first = request.find(' ');
    const size_t second = first == std::string::npos
                                  ? std::string::npos : request.find(' ', first + 1);
    if (first == std::string::npos || second == std::string::npos ||
        request.find(' ', second + 1) != std::string::npos ||
        request.substr(0, first) != "RESIZE") {
        (void)WriteAll(fd, "ERR REQUEST\n", 12);
        return false;
    }

    uint64_t startBytes = 0, lengthBytes = 0;
    if (!ParseU64(request.substr(first + 1, second - first - 1), &startBytes) ||
        !ParseU64(request.substr(second + 1), &lengthBytes) ||
        lengthBytes == 0 || startBytes % 512 != 0 || lengthBytes % 512 != 0 ||
        startBytes > UINT64_MAX - lengthBytes ||
        startBytes > static_cast<uint64_t>(LLONG_MAX) ||
        lengthBytes > static_cast<uint64_t>(LLONG_MAX)) {
        (void)WriteAll(fd, "ERR RANGE\n", 10);
        return false;
    }

    std::string diskPath;
    dev_t expectedDiskDevice = 0;
    uint64_t currentStart = 0, currentSize = 0, totalSectors = 0;
    if (!ResolveActiveDisk(&diskPath, &expectedDiskDevice, &currentStart,
                           &currentSize, &totalSectors)) {
        (void)WriteAll(fd, "ERR DEVICE\n", 11);
        return false;
    }

    const uint64_t startSectors = startBytes / 512;
    const uint64_t lengthSectors = lengthBytes / 512;
    if (startSectors != currentStart || lengthSectors < currentSize ||
        startSectors >= totalSectors || lengthSectors > totalSectors - startSectors) {
        (void)WriteAll(fd, "ERR GEOMETRY\n", 13);
        return false;
    }

    const int diskFd = open(diskPath.c_str(), O_RDWR | O_CLOEXEC | O_NOFOLLOW);
    if (diskFd < 0) {
        (void)WriteAll(fd, "ERR OPEN\n", 9);
        return false;
    }

    struct stat openedStat {};
    uint64_t diskBytes = 0;
    const bool diskValid = fstat(diskFd, &openedStat) == 0 &&
                           S_ISBLK(openedStat.st_mode) &&
                           openedStat.st_rdev == expectedDiskDevice &&
                           ioctl(diskFd, BLKGETSIZE64, &diskBytes) == 0 &&
                           startBytes <= diskBytes &&
                           lengthBytes <= diskBytes - startBytes;
    if (!diskValid) {
        close(diskFd);
        (void)WriteAll(fd, "ERR DISK\n", 9);
        return false;
    }

    struct blkpg_partition partition {};
    partition.pno = 5;
    partition.start = static_cast<long long>(startBytes);
    partition.length = static_cast<long long>(lengthBytes);
    struct blkpg_ioctl_arg argument {};
    argument.op = BLKPG_RESIZE_PARTITION;
    argument.datalen = sizeof(partition);
    argument.data = &partition;

    const int result = ioctl(diskFd, BLKPG, &argument);
    close(diskFd);
    if (result != 0) {
        (void)WriteAll(fd, "ERR BLKPG\n", 10);
        return false;
    }

    return WriteAll(fd, "OK\n", 3);
}
}  // namespace

int main() {
    const int server = android_get_control_socket(kSocketName);
    if (server < 0) {
        perror("android_get_control_socket");
        return 1;
    }

    for (;;) {
        const int client = accept4(server, nullptr, nullptr, SOCK_CLOEXEC);
        if (client < 0) {
            if (errno == EINTR) continue;
            perror("accept4");
            sleep(1);
            continue;
        }

        struct timeval timeout {.tv_sec = 5, .tv_usec = 0};
        (void)setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        (void)setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
        (void)HandleRequest(client);
        close(client);
    }
}
