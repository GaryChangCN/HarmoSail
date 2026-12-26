// SPDX-License-Identifier: GPL-2.0-only
#include "overlay_resize.hpp"
#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <stdexcept>
#include <system_error>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#include <vector>

namespace harmosail {
namespace {
constexpr off_t MiB = 1048576;
constexpr auto scratchName = ".harmosail-offline-resize";
// The maintenance kernel uses the built-in two-disk configuration. ubdb
// is the copy, never the live overlay. ubda is a disposable blank data disk.
constexpr auto candidateName = "harmosail-alpine.ext4";
constexpr int directoryFlags = O_DIRECTORY | O_RDONLY | O_CLOEXEC | O_NOFOLLOW;
constexpr uint64_t reserve = 1792 * MiB;

std::string overlayName(const std::string& image) {
    if (image.size() < 20 || image.size() > 160 || image.compare(0, 13, "harmosail-vm-") ||
        image.compare(image.size() - 6, 6, ".erofs") ||
        image.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") != std::string::npos)
        throw std::invalid_argument("Invalid overlay name");
    return image + ".state.ext4";
}

uint64_t requiredBytes(const struct stat& st) {
    return uint64_t(st.st_blocks) * 512 + reserve;
}

[[noreturn]] void failure(const char* action) {
    throw std::system_error(errno, std::generic_category(), action);
}

struct Fd {
    int value;
    explicit Fd(int fd) : value(fd) { if (fd < 0) failure("open resize file"); }
    ~Fd() { close(value); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
};

void lockDirectory(int dir) {
    if (flock(dir, LOCK_EX | LOCK_NB)) failure("lock disk directory");
}

void removeScratch(int dir, int scratch) {
    for (const char* name : {candidateName, "harmosail-data.ext4", ".harmosail-data.initializing"}) {
        if (unlinkat(scratch, name, 0) && errno != ENOENT) failure("discard offline copy");
    }
    if (unlinkat(dir, scratchName, AT_REMOVEDIR) && errno != ENOENT) failure("remove resize directory");
}

void cleanup(int dir) {
    const int fd = openat(dir, scratchName, directoryFlags);
    if (fd < 0 && errno == ENOENT) return;
    Fd scratch(fd);
    lockDirectory(fd);
    removeScratch(dir, fd);
}

void checkSpace(int dir, uint64_t bytes) {
    struct statvfs info{};
    if (fstatvfs(dir, &info)) failure("query available space");
    if (!info.f_frsize || info.f_bavail < (bytes + info.f_frsize - 1) / info.f_frsize)
        throw std::system_error(ENOSPC, std::generic_category(), "offline copy");
}

void checkCancelled(const ResizeCancel& cancelled) {
    if (cancelled()) throw std::runtime_error("Disk resize interrupted");
}

void copySparse(int from, int to, off_t length, const ResizeCancel& cancelled) {
    if (ftruncate(to, length)) failure("initialize offline copy");
    std::vector<unsigned char> data(MiB);
    static constexpr std::array<unsigned char, 4096> zeros{};
    off_t end = 0, nextSpaceCheck = 64 * MiB;
    for (off_t pos = 0; pos < length;) {
        checkCancelled(cancelled);
        if (pos >= end) {
            end = length;
#if defined(SEEK_HOLE) && defined(SEEK_DATA)
            const off_t next = lseek(from, pos, SEEK_DATA);
            if (next < 0 && errno == ENXIO) break;
            if (next >= 0) {
                if (next >= length) break;
                pos = next;
                const off_t hole = lseek(from, pos, SEEK_HOLE);
                if (hole > pos) end = std::min(hole, length);
            } else if (errno != EINVAL && errno != ENOTSUP) failure("find overlay data");
#endif
        }
        const auto count = static_cast<size_t>(std::min(MiB, end - pos));
        for (size_t read = 0; read < count;) {
            const ssize_t n = pread(from, data.data() + read, count - read, pos + read);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) throw std::runtime_error("Cannot read full overlay extent");
            read += static_cast<size_t>(n);
        }
        for (size_t index = 0; index < count;) {
            const auto bytes = std::min(zeros.size(), count - index);
            if (std::memcmp(data.data() + index, zeros.data(), bytes) == 0) {
                index += bytes;
                continue;
            }
            auto begin = index;
            do {
                index = std::min(count, index + zeros.size());
            } while (index < count && std::memcmp(data.data() + index, zeros.data(),
                                                   std::min(zeros.size(), count - index)) != 0);
            while (begin < index) {
                ssize_t n = pwrite(to, data.data() + begin, index - begin, pos + begin);
                if (n < 0 && errno == EINTR) continue;
                if (n < 0) failure("write offline copy");
                if (!n) throw std::runtime_error("No progress writing offline copy");
                begin += static_cast<size_t>(n);
            }
        }
        pos += count;
        if (pos >= nextSpaceCheck) {
            checkSpace(to, reserve);
            nextSpaceCheck = pos + 64 * MiB;
        }
    }
    if (fsync(to)) failure("flush offline copy");
}

// The initial volume can need journal replay. Only the post-fsck copy must
// have the clean flag and no pending journal recovery. All fields are LE.
std::array<unsigned char, 16> checkExt4(int fd, unsigned sizeMiB, bool requireClean) {
    unsigned char super[1024];
    if (pread(fd, super, sizeof(super), 1024) != sizeof(super))
        throw std::runtime_error("Cannot read ext4 superblock");
    auto field = [&](size_t offset) -> uint32_t {
        uint32_t value = 0;
        for (unsigned i = 0; i < 4; ++i) value |= uint32_t(super[offset + i]) << (8 * i);
        return value;
    };
    const uint32_t logBlock = field(0x18);
    const uint32_t incompat = field(0x60);
    const uint64_t blocks = field(4) | ((incompat & 0x80) ? uint64_t(field(0x150)) << 32 : 0);
    if ((field(0x38) & 0xffff) != 0xef53 || logBlock > 2 ||
        blocks != (uint64_t(sizeMiB) << (10 - logBlock)) ||
        (requireClean && ((field(0x3a) & 0xffff) != 1 || (incompat & 4))))
        throw std::runtime_error("Unexpected ext4 size or recovery state");
    std::array<unsigned char, 16> uuid{};
    std::copy_n(super + 0x68, uuid.size(), uuid.begin());
    return uuid;
}
}

void discardInterruptedResize(const std::string& filesDir) {
    Fd dir(open(filesDir.c_str(), directoryFlags));
    lockDirectory(dir.value);
    cleanup(dir.value);
}

uint64_t resizeRequiredBytes(const std::string& filesDir, const std::string& image) {
    Fd dir(open(filesDir.c_str(), directoryFlags));
    struct stat st{};
    if (fstatat(dir.value, overlayName(image).c_str(), &st, AT_SYMLINK_NOFOLLOW) || !S_ISREG(st.st_mode))
        throw std::runtime_error("Cannot read overlay allocation");
    return requiredBytes(st);
}

void shrinkOverlay(const std::string& filesDir, const std::string& image, unsigned fromMiB,
                   unsigned targetMiB, const ResizeBoot& boot, const ResizeCancel& cancelled) {
    const auto name = overlayName(image);
    if ((fromMiB != 8192 && fromMiB != 4096) || (targetMiB != 4096 && targetMiB != 2048) ||
        targetMiB >= fromMiB)
        throw std::invalid_argument("Invalid offline resize request");
    Fd dir(open(filesDir.c_str(), directoryFlags));
    lockDirectory(dir.value);
    cleanup(dir.value);
    Fd source(openat(dir.value, name.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    struct stat before{};
    if (fstat(source.value, &before) || !S_ISREG(before.st_mode) || before.st_size != MiB * fromMiB)
        throw std::runtime_error("Original disk size changed");
    const auto uuid = checkExt4(source.value, fromMiB, false);
    checkSpace(dir.value, requiredBytes(before));
    if (mkdirat(dir.value, scratchName, 0700)) failure("create resize directory");
    Fd scratch(openat(dir.value, scratchName, directoryFlags));
    try {
        Fd candidate(openat(scratch.value, candidateName,
                            O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600));
        copySparse(source.value, candidate.value, before.st_size, cancelled);
        checkSpace(dir.value, reserve);
        checkCancelled(cancelled);
        if (!boot(filesDir + "/" + scratchName, targetMiB))
            throw std::runtime_error("Offline filesystem checks or resize failed");
        checkCancelled(cancelled);
        lockDirectory(scratch.value);
        struct stat after{}, held{}, named{};
        if (fstatat(dir.value, name.c_str(), &after, AT_SYMLINK_NOFOLLOW) ||
            before.st_dev != after.st_dev || before.st_ino != after.st_ino ||
            before.st_size != after.st_size || before.st_mtime != after.st_mtime ||
            fstat(candidate.value, &held) || fstatat(scratch.value, candidateName, &named, AT_SYMLINK_NOFOLLOW) ||
            named.st_dev != held.st_dev || named.st_ino != held.st_ino || held.st_size < targetMiB * MiB)
            throw std::runtime_error("Disk changed during offline resize");
        if (checkExt4(candidate.value, targetMiB, true) != uuid)
            throw std::runtime_error("Offline copy belongs to another filesystem");
        if (ftruncate(candidate.value, targetMiB * MiB) || fsync(candidate.value))
            failure("finalize resized filesystem");
        checkCancelled(cancelled);
        if (renameat(scratch.value, candidateName, dir.value, name.c_str())) failure("publish resized disk");
        // After this atomic commit either complete disk is usable. A leftover
        // empty staging directory will be reclaimed at the next cold start.
        fsync(dir.value);
    } catch (...) {
        try { removeScratch(dir.value, scratch.value); } catch (...) {}
        throw;
    }
    try { removeScratch(dir.value, scratch.value); } catch (...) {}
}
}
