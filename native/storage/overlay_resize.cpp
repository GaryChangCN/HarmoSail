// SPDX-License-Identifier: GPL-2.0-only
#include "overlay_resize.hpp"
#include "volume_backup.hpp"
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
#include <zlib.h>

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
        image.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") !=
            std::string::npos)
        throw std::invalid_argument("Invalid overlay name");
    return image + ".state.ext4";
}

uint64_t requiredBytes(int fd, const std::string& image, const struct stat& st) {
    struct stat base {};
    if (fstatat(fd, image.c_str(), &base, AT_SYMLINK_NOFOLLOW) || !S_ISREG(base.st_mode) || base.st_size <= 0)
        throw std::runtime_error("Cannot read system image");
    return uint64_t(st.st_blocks) * 512 + base.st_size + reserve;
}

[[noreturn]] void failure(const char* action) { throw std::system_error(errno, std::generic_category(), action); }

struct Fd {
    int value;
    explicit Fd(int fd) : value(fd) {
        if (fd < 0) failure("open resize file");
    }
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
    struct statvfs info {};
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
            } else if (errno != EINVAL && errno != ENOTSUP)
                failure("find overlay data");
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
            } while (index < count &&
                     std::memcmp(data.data() + index, zeros.data(), std::min(zeros.size(), count - index)) != 0);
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
        for (unsigned i = 0; i < 4; ++i)
            value |= uint32_t(super[offset + i]) << (8 * i);
        return value;
    };
    const uint32_t logBlock = field(0x18);
    const uint32_t incompat = field(0x60);
    const uint64_t blocks = field(4) | ((incompat & 0x80) ? uint64_t(field(0x150)) << 32 : 0);
    if ((field(0x38) & 0xffff) != 0xef53 || logBlock > 2 || blocks != (uint64_t(sizeMiB) << (10 - logBlock)) ||
        (requireClean && ((field(0x3a) & 0xffff) != 1 || (incompat & 4))))
        throw std::runtime_error("Unexpected ext4 size or recovery state");
    std::array<unsigned char, 16> uuid{};
    std::copy_n(super + 0x68, uuid.size(), uuid.begin());
    return uuid;
}

// A small durable record selects a matching base and upper. Slot zero is
// the existing installation. Never rename a candidate over its source.
struct Generations {
    int root;
    std::string image, record;
    int active = 0, previous = -1, trial = -1;
    bool testing = false, movingProjects = false;

    std::string folder(int slot) const {
        if (slot < 0 || slot > 2) throw std::runtime_error("Invalid volume slot");
        return slot ? ".linux-" + image + "-" + std::to_string(slot) : ".";
    }
    int openSlot(int slot) const { return openat(root, folder(slot).c_str(), directoryFlags); }
    static bool exists(int dir, const std::string& name) {
        struct stat st {};
        if (!fstatat(dir, name.c_str(), &st, AT_SYMLINK_NOFOLLOW)) {
            if (!S_ISREG(st.st_mode)) throw std::runtime_error("Unexpected volume type");
            return true;
        }
        if (errno != ENOENT) failure("inspect volume");
        return false;
    }
    Generations(int dir, const std::string& name) : root(dir), image(name), record(name + ".volumes") {
        overlayName(image);
        if (!exists(root, record)) {
            for (int slot : {1, 2}) {
                struct stat st {};
                if (!fstatat(root, folder(slot).c_str(), &st, AT_SYMLINK_NOFOLLOW) || errno != ENOENT)
                    throw std::runtime_error("Volume index missing");
            }
            return;
        }
        Fd file(openat(root, record.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC));
        unsigned char bytes[13]{};
        if (read(file.value, bytes, sizeof(bytes)) != 12 || memcmp(bytes, "HS01", 4) ||
            checksum(bytes) != readChecksum(bytes) || bytes[4] < '0' || bytes[4] > '2' || bytes[5] < '0' ||
            bytes[5] > '3' || bytes[6] < '0' || bytes[6] > '3' || (bytes[7] < '0' || bytes[7] > '3'))
            throw std::runtime_error("Unknown volume format");
        active = bytes[4] - '0';
        previous = bytes[5] - '1';
        trial = bytes[6] - '1';
        testing = (bytes[7] - '0') & 1;
        movingProjects = (bytes[7] - '0') & 2;
        if (previous == active || trial == active || (previous >= 0 && trial >= 0) ||
            ((testing || movingProjects) && trial < 0))
            throw std::runtime_error("Invalid volume index");
    }
    static uint32_t checksum(const unsigned char* bytes) { return crc32(0, bytes, 8); }
    static uint32_t readChecksum(const unsigned char* bytes) {
        uint32_t stored;
        memcpy(&stored, bytes + 8, sizeof(stored));
        return stored;
    }
    void save() const {
        const auto temp = record + ".tmp";
        unsigned char data[12] = {'H', 'S', '0', '1'};
        data[4] = '0' + active;
        data[5] = '1' + previous;
        data[6] = '1' + trial;
        data[7] = '0' + testing + 2 * movingProjects;
        const auto crc = checksum(data);
        memcpy(data + 8, &crc, sizeof(crc));
        Fd fd(openat(root, temp.c_str(), O_CREAT | O_TRUNC | O_WRONLY | O_NOFOLLOW | O_CLOEXEC, 0600));
        if (write(fd.value, data, sizeof(data)) != sizeof(data) || fsync(fd.value) ||
            renameat(root, temp.c_str(), root, record.c_str()) || fsync(root))
            failure("commit volume index");
    }
    void erase(int slot) const {
        if (slot < 0 || slot == active || slot == trial || slot == previous)
            throw std::runtime_error("Volume is still in use");
        int fd = openSlot(slot);
        if (fd < 0 && errno == ENOENT) return;
        Fd dir(fd);
        if (slot) lockDirectory(fd);
        for (const auto* suffix :
             {".state.ext4", ".projects.ext4", ".projects.on", ".projects.new", ".projects.known"}) {
            if (unlinkat(fd, (image + suffix).c_str(), 0) && errno != ENOENT) failure("release retired volume");
        }
        for (const auto* suffix : {"", ".known", ".fresh", ".sha256"}) {
            if (unlinkat(fd, (image + suffix).c_str(), 0) && errno != ENOENT) failure("release retired image");
        }
        if (fsync(fd)) failure("flush retired slot");
    }
    int create() {
        if (previous >= 0 || trial >= 0)
            throw std::runtime_error("Keep or clear the existing recovery point first");
        const int slot = active == 1 ? 2 : 1;
        save(); // Any generation directory created after this is accounted for.
        if (mkdirat(root, folder(slot).c_str(), 0700) && errno != EEXIST) failure("create disk generation");
        erase(slot);
        return slot;
    }
    // The HarmonyOS sandbox disallows hard links. Journal the handoff of
    // the sole project file before rename, so either side of a crash can
    // be recovered without copying or overwriting a user volume.
    void handoff(int from, int to) const {
        if (!movingProjects) return;
        const auto data = image + ".projects.ext4";
        const bool src = exists(from, data), dst = exists(to, data);
        if (src == dst) throw std::runtime_error("Ambiguous project volume");
        if (src && renameat(from, data.c_str(), to, data.c_str())) failure("move project volume");
        if (fsync(to) || fsync(from)) failure("flush project move");
    }
    void preserveProjects(int src, int dst, bool mount) {
        const auto data = image + ".projects.ext4";
        if (exists(dst, data)) return; // A backup may supply its own data disk.
        movingProjects = exists(src, data);
        if (!movingProjects && (exists(src, image + ".projects.known") || exists(src, image + ".projects.on")))
            throw std::runtime_error("Missing project disk");
        if (mount) {
            for (auto suffix : {".projects.on", ".projects.new"}) {
                if (!exists(src, image + suffix)) continue;
                Fd marker(openat(dst, (image + suffix).c_str(), O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0600));
                if (fsync(marker.value)) failure("copy mount choice");
            }
        }
    }
    void prepare(int slot) {
        Fd dir(openSlot(slot));
        if (!exists(dir.value, image) || !exists(dir.value, overlayName(image)))
            throw std::runtime_error("Missing Linux system or writable volume");
        Fd known(openat(dir.value, (image + ".known").c_str(), O_CREAT | O_WRONLY | O_NOFOLLOW | O_CLOEXEC, 0600));
        if (fsync(known.value) || fsync(dir.value)) failure("flush new Linux generation");
        trial = slot;
        previous = -1;
        save();
    }
    void recover() {
        if (testing) {
            Fd candidate(openSlot(trial)), original(openSlot(active));
            if (trial) lockDirectory(candidate.value);
            handoff(candidate.value, original.value);
            movingProjects = false;
            previous = trial;
            trial = -1;
            testing = false;
            save();
        }
        for (int slot : {1, 2})
            if (slot != active && slot != previous && slot != trial) erase(slot);
    }
    std::string status() const {
        int slot = testing ? trial : active;
        Fd dir(openSlot(slot));
        auto size = [&](const std::string& suffix) -> long long {
            struct stat st {};
            if (!exists(dir.value, image + suffix)) return 0;
            if (fstatat(dir.value, (image + suffix).c_str(), &st, AT_SYMLINK_NOFOLLOW)) failure("read disk size");
            return st.st_size;
        };
        long long capacity = size(".state.ext4");
        struct stat upper {};
        if (capacity && fstatat(dir.value, overlayName(image).c_str(), &upper, AT_SYMLINK_NOFOLLOW))
            failure("read overlay allocation");
        long long projects = size(".projects.ext4");
        long long previousCapacity = 0;
        if (previous >= 0) {
            Fd old(openSlot(previous));
            struct stat st {};
            if (!fstatat(old.value, overlayName(image).c_str(), &st, AT_SYMLINK_NOFOLLOW))
                previousCapacity = st.st_size;
        }
        bool attached = exists(dir.value, image + ".projects.on") || exists(dir.value, image + ".projects.new");
        return "{\"slot\":\"" + folder(slot) + "\",\"capacity\":" + std::to_string(capacity) +
               ",\"allocated\":" + std::to_string(upper.st_blocks * 512LL) +
               ",\"projects\":" + std::to_string(projects) + ",\"attached\":" + (attached ? "true" : "false") +
               ",\"previousCapacity\":" + std::to_string(previousCapacity) +
               ",\"previous\":" + std::to_string(previous) + ",\"trial\":" + std::to_string(trial) +
               ",\"testing\":" + (testing ? "true" : "false") + "}";
    }
};
} // namespace

std::string volumeAction(const std::string& filesDir, const std::string& image, const std::string& action,
                         int file) {
    Fd root(open(filesDir.c_str(), directoryFlags));
    // Confirm is the only write while the guest holds the running slot's lock.
    // The catalog lock also serializes confirmations against offline operations.
    Fd catalog(openat(root.value, ".linux-storage.lock", O_CREAT | O_RDWR | O_NOFOLLOW | O_CLOEXEC, 0600));
    lockDirectory(catalog.value);
    Generations state(root.value, image);
    if (action == "status") return state.status();
    if (action == "confirm") {
        if (!state.testing || state.trial < 0) throw std::runtime_error("No boot to confirm");
        state.previous = state.active;
        state.active = state.trial;
        state.trial = -1;
        state.testing = false;
        state.movingProjects = false;
        state.save();
        return state.status();
    }
    lockDirectory(root.value);
    Fd current(state.openSlot(state.active));
    if (state.active) lockDirectory(current.value);
    if (action == "recover") {
        state.recover();
        if (state.exists(current.value, image + ".projects.ext4")) {
            Fd known(openat(current.value, (image + ".projects.known").c_str(),
                            O_CREAT | O_WRONLY | O_NOFOLLOW | O_CLOEXEC, 0600));
            if (fsync(current.value)) failure("register project disk");
        }
    } else if (action == "begin") {
        if (state.testing || state.trial < 0) throw std::runtime_error("No pending generation");
        Fd trial(state.openSlot(state.trial));
        if (!state.exists(trial.value, image) || !state.exists(trial.value, overlayName(image)))
            throw std::runtime_error("Incomplete generation");
        if (state.trial) lockDirectory(trial.value);
        state.testing = true;
        state.save();
        state.handoff(current.value, trial.value);
    } else if (state.testing || state.trial >= 0) {
        throw std::runtime_error("Another operation is pending");
    } else if (action == "rollback") {
        if (state.previous < 0) throw std::runtime_error("No recovery point");
        Fd dest(state.openSlot(state.previous));
        if (state.previous) lockDirectory(dest.value);
        state.preserveProjects(current.value, dest.value, false);
        state.prepare(state.previous);
    } else if (action == "discard") {
        int slot = state.previous;
        if (slot < 0) throw std::runtime_error("No recovery point");
        state.previous = -1;
        state.save();
        state.erase(slot);
    } else if (action == "export") {
        if ((state.exists(current.value, image + ".projects.known") ||
             state.exists(current.value, image + ".projects.on")) &&
            !state.exists(current.value, image + ".projects.ext4"))
            throw std::runtime_error("Missing project disk");
        exportVolumes(current.value, image, file);
    } else if (action == "import") {
        int slot = state.create();
        Fd dest(state.openSlot(slot));
        try {
            importVolumes(dest.value, image, file);
            state.preserveProjects(current.value, dest.value, false);
            state.prepare(slot);
        } catch (...) {
            if (state.trial < 0) state.erase(slot);
            throw;
        }
    } else if (action == "attach" || action == "detach") {
        const auto enable = image + ".projects.on", create = image + ".projects.new";
        if (action == "attach") {
            const bool present = state.exists(current.value, image + ".projects.ext4");
            if (!present &&
                (state.exists(current.value, enable) || state.exists(current.value, image + ".projects.known")))
                throw std::runtime_error("Missing project disk");
            Fd marker(openat(current.value, (present ? enable : create).c_str(),
                             O_CREAT | O_WRONLY | O_NOFOLLOW | O_CLOEXEC, 0600));
            if (fsync(marker.value)) failure("enable project disk");
        } else {
            for (const auto& name : {enable, create})
                if (unlinkat(current.value, name.c_str(), 0) && errno != ENOENT) failure("detach project disk");
        }
        if (fsync(current.value)) failure("save project mount");
    } else
        throw std::invalid_argument("Unknown storage operation");
    return state.status();
}

void discardInterruptedResize(const std::string& filesDir) {
    Fd dir(open(filesDir.c_str(), directoryFlags));
    lockDirectory(dir.value);
    cleanup(dir.value);
}

uint64_t resizeRequiredBytes(const std::string& filesDir, const std::string& image) {
    Fd dir(open(filesDir.c_str(), directoryFlags));
    struct stat st {};
    if (fstatat(dir.value, overlayName(image).c_str(), &st, AT_SYMLINK_NOFOLLOW) || !S_ISREG(st.st_mode))
        throw std::runtime_error("Cannot read overlay allocation");
    return requiredBytes(dir.value, image, st);
}

void resizeOverlay(const std::string& filesDir, const std::string& image, unsigned fromMiB, unsigned targetMiB,
                   const ResizeBoot& boot, const ResizeCancel& cancelled) {
    const auto name = overlayName(image);
    if ((fromMiB != 8192 && fromMiB != 4096 && fromMiB != 2048) ||
        (targetMiB != 8192 && targetMiB != 4096 && targetMiB != 2048) || targetMiB == fromMiB)
        throw std::invalid_argument("Invalid offline resize request");
    Fd root(open(filesDir.c_str(), directoryFlags));
    Fd catalog(openat(root.value, ".linux-storage.lock", O_CREAT | O_RDWR | O_NOFOLLOW | O_CLOEXEC, 0600));
    lockDirectory(catalog.value);
    lockDirectory(root.value);
    Generations state(root.value, image);
    Fd dir(state.openSlot(state.active));
    if (state.active) lockDirectory(dir.value);
    cleanup(root.value);
    Fd source(openat(dir.value, name.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    struct stat before {};
    if (fstat(source.value, &before) || !S_ISREG(before.st_mode) || before.st_size != MiB * fromMiB)
        throw std::runtime_error("Original disk size changed");
    const auto uuid = checkExt4(source.value, fromMiB, false);
    checkSpace(dir.value, requiredBytes(dir.value, image, before));
    const int slot = state.create();
    if (mkdirat(root.value, scratchName, 0700)) failure("create resize directory");
    Fd scratch(openat(root.value, scratchName, directoryFlags));
    try {
        Fd candidate(
            openat(scratch.value, candidateName, O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600));
        copySparse(source.value, candidate.value, before.st_size, cancelled);
        if (targetMiB > fromMiB && ftruncate(candidate.value, MiB * targetMiB)) failure("grow copy");
        checkSpace(dir.value, reserve);
        checkCancelled(cancelled);
        if (!boot(filesDir + "/" + scratchName, targetMiB))
            throw std::runtime_error("Offline filesystem checks or resize failed");
        checkCancelled(cancelled);
        lockDirectory(scratch.value);
        struct stat after{}, held{}, named{};
        if (fstatat(dir.value, name.c_str(), &after, AT_SYMLINK_NOFOLLOW) || before.st_dev != after.st_dev ||
            before.st_ino != after.st_ino || before.st_size != after.st_size ||
            before.st_mtime != after.st_mtime || fstat(candidate.value, &held) ||
            fstatat(scratch.value, candidateName, &named, AT_SYMLINK_NOFOLLOW) || named.st_dev != held.st_dev ||
            named.st_ino != held.st_ino || held.st_size < targetMiB * MiB)
            throw std::runtime_error("Disk changed during offline resize");
        if (checkExt4(candidate.value, targetMiB, true) != uuid)
            throw std::runtime_error("Offline copy belongs to another filesystem");
        if (ftruncate(candidate.value, targetMiB * MiB) || fsync(candidate.value))
            failure("finalize resized filesystem");
        checkCancelled(cancelled);
        Fd dest(state.openSlot(slot));
        Fd lower(openat(dir.value, image.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
        Fd duplicate(openat(dest.value, image.c_str(), O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC, 0600));
        struct stat base {};
        if (fstat(lower.value, &base) || !S_ISREG(base.st_mode) || base.st_size <= 0)
            throw std::runtime_error("Missing Debian base");
        copySparse(lower.value, duplicate.value, base.st_size, cancelled);
        std::vector<unsigned char> left(MiB), right(MiB);
        for (off_t pos = 0; pos < base.st_size; pos += MiB) {
            checkCancelled(cancelled);
            const auto n = std::min(MiB, base.st_size - pos);
            if (pread(lower.value, left.data(), n, pos) != n ||
                pread(duplicate.value, right.data(), n, pos) != n || memcmp(left.data(), right.data(), n))
                throw std::runtime_error("Base copy verification failed");
        }
        state.preserveProjects(dir.value, dest.value, true);
        if (renameat(scratch.value, candidateName, dest.value, name.c_str())) failure("stage resized disk");
        state.prepare(slot);
    } catch (...) {
        try {
            removeScratch(root.value, scratch.value);
            if (state.trial < 0) state.erase(slot);
        } catch (...) {
        }
        throw;
    }
    try {
        removeScratch(root.value, scratch.value);
    } catch (...) {
    }
}
} // namespace harmosail
