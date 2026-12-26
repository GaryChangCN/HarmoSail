// SPDX-License-Identifier: GPL-2.0-only
#include "volume_backup.hpp"
#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <stdexcept>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#include <vector>
#include <zlib.h>

namespace harmosail {
namespace {
constexpr uint64_t MiB = 1048576;
constexpr uint64_t maxLength = 16384 * MiB;
constexpr uint64_t reserve = 1536 * MiB;
constexpr char signature[] = "HarmoSail-Debian-1";
const char* parts[] = {"", ".state.ext4", ".projects.ext4"};

struct File {
    int fd;
    explicit File(int value) : fd(value) {
        if (fd < 0) throw std::runtime_error("Cannot open volume");
    }
    ~File() { close(fd); }
    File(const File&) = delete;
};

void require(bool valid) {
    if (!valid) throw std::runtime_error("Incomplete or invalid Linux backup");
}

struct Archive {
    gzFile file;
    uint32_t checksum = 0, length = 0;
    Archive(int fd, bool writing) {
        const int copy = dup(fd);
        require(copy >= 0);
        file = gzdopen(copy, writing ? "wb1" : "rb");
        if (!file) {
            close(copy);
            throw std::runtime_error("Cannot open archive");
        }
    }
    Archive(const Archive&) = delete;
    ~Archive() {
        if (file) gzclose(file);
    }
    void put(const void* data, unsigned size) { require(gzwrite(file, data, size) == int(size)); }
    void get(void* data, unsigned size) {
        require(gzread(file, data, size) == int(size));
        checksum = crc32(checksum, static_cast<Bytef*>(data), size);
        length += size;
    }
    void verifyTrailer(int fd) const {
        // Some zlib implementations accept EOF halfway through a gzip trailer.
        struct stat st {};
        uint32_t trailer[2];
        require(!fstat(fd, &st) && st.st_size >= 18 &&
                pread(fd, trailer, sizeof(trailer), st.st_size - 8) == sizeof(trailer) && trailer[0] == checksum &&
                trailer[1] == length);
    }
    void finish() {
        int code = gzclose(file);
        file = nullptr;
        require(code == Z_OK);
    }
};

void volumeLength(uint64_t size, unsigned part) {
    require(size >= (part ? 256 * MiB : 4096) && size <= maxLength && size % (part ? 4096 : 512) == 0);
}

void checkVolume(int fd, unsigned part) {
    unsigned char magic[4]{};
    if (!part)
        require(pread(fd, magic, 4, 1024) == 4 && !memcmp(magic, "\xe2\xe1\xf5\xe0", 4));
    else
        require(pread(fd, magic, 2, 1080) == 2 && magic[0] == 0x53 && magic[1] == 0xef);
}

void space(int fd, uint64_t needed) {
    struct statvfs v {};
    if (fstatvfs(fd, &v) || !v.f_frsize || v.f_bavail < (needed + reserve + v.f_frsize - 1) / v.f_frsize)
        throw std::runtime_error("Insufficient space for backup");
}
} // namespace

// Version 1 uses little-endian sizes (all supported hosts are little-endian).
// One gzip stream covers the header, lengths and contents, including zero holes.
void exportVolumes(int directory, const std::string& image, int output) {
    struct stat destination {};
    require(!fstat(output, &destination) && destination.st_size == 0);
    Archive archive(output, true);
    archive.put(signature, sizeof(signature));
    std::vector<unsigned char> data(MiB);
    for (unsigned part = 0; part < 3; ++part) {
        const auto name = image + parts[part];
        int fd = openat(directory, name.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
        uint64_t size = 0;
        if (part == 2 && fd < 0 && errno == ENOENT) {
            archive.put(&size, sizeof(size));
            break;
        }
        File input(fd);
        struct stat st {};
        require(!fstat(fd, &st) && S_ISREG(st.st_mode));
        size = st.st_size;
        volumeLength(size, part);
        checkVolume(fd, part);
        archive.put(&size, sizeof(size));
        for (uint64_t offset = 0; offset < size;) {
            const unsigned count = std::min(MiB, size - offset);
            require(pread(fd, data.data(), count, offset) == count);
            archive.put(data.data(), count);
            offset += count;
        }
    }
    archive.finish();
    require(!fsync(output));
}

void importVolumes(int directory, const std::string& image, int input) {
    Archive archive(input, false);
    require(gzdirect(archive.file) == 0);
    char header[sizeof(signature)];
    archive.get(header, sizeof(header));
    require(!memcmp(header, signature, sizeof(header)));
    std::vector<unsigned char> data(MiB);
    static const std::array<unsigned char, 4096> zero{};
    for (unsigned part = 0; part < 3; ++part) {
        uint64_t size = 0;
        archive.get(&size, sizeof(size));
        if (part == 2 && !size) break;
        volumeLength(size, part);
        File target(openat(directory, (image + parts[part]).c_str(),
                           O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC | O_RDWR, 0600));
        require(!ftruncate(target.fd, size));
        for (uint64_t offset = 0; offset < size;) {
            const unsigned count = std::min(MiB, size - offset);
            archive.get(data.data(), count);
            if (!(offset % (16 * MiB))) space(directory, 16 * MiB);
            for (unsigned pos = 0; pos < count;) {
                auto begin = pos;
                while (pos < count && memcmp(data.data() + pos, zero.data(), std::min(4096u, count - pos)))
                    pos += std::min(4096u, count - pos);
                if (pos != begin)
                    require(pwrite(target.fd, data.data() + begin, pos - begin, offset + begin) == pos - begin);
                else
                    pos += std::min(4096u, count - pos);
            }
            offset += count;
        }
        require(!fsync(target.fd));
        checkVolume(target.fd, part);
    }
    unsigned char end;
    require(gzread(archive.file, &end, 1) == 0 && gzeof(archive.file));
    archive.verifyTrailer(input);
    archive.finish();
    require(!fsync(directory));
}
} // namespace harmosail
