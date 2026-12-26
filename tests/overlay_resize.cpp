// SPDX-License-Identifier: GPL-2.0-only
// Exercise the production copy/check/publish path on disposable sparse files.
#include "overlay_resize.hpp"
#include <cassert>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <fcntl.h>
#include <stdexcept>
#include <string>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace fs = std::filesystem;
constexpr uint64_t MiB = 1048576;

static int run(std::initializer_list<const char*> args) {
    const auto child = fork();
    assert(child >= 0);
    if (!child) {
        const char* argv[24]{};
        assert(args.size() < 24);
        size_t n = 0;
        for (auto arg : args)
            argv[n++] = arg;
        execvp(argv[0], const_cast<char* const*>(argv));
        _exit(127);
    }
    int status;
    assert(waitpid(child, &status, 0) == child && WIFEXITED(status));
    return WEXITSTATUS(status);
}

static void rejected(const std::function<void()>& action) {
    try {
        action();
    } catch (const std::exception&) {
        return;
    }
    throw std::runtime_error("Unsafe resize accepted");
}

int main(int argc, char** argv) {
    const auto old = fs::current_path();
    auto pattern = (fs::temp_directory_path() / "harmosail-resize-XXXXXX").string();
    const char* root = mkdtemp(pattern.data());
    assert(root);
    fs::current_path(root);
    struct Cleanup {
        fs::path original, temp;
        ~Cleanup() {
            fs::current_path(original);
            fs::remove_all(temp);
        }
    } cleanup{old, root};
    const std::string image = "harmosail-vm-test.erofs";
    std::string disk = image + ".state.ext4";
    const char* scratch = ".harmosail-offline-resize";
    const auto never = [] { return false; };
    const auto resize = [&](const std::string& directory, unsigned target) {
        const auto copy = directory + "/harmosail-alpine.ext4";
        const auto size = std::to_string(target);
        assert(fs::is_regular_file(copy) && !fs::equivalent(copy, disk));
        if (argc == 2) return run({argv[1], copy.c_str(), size.c_str()}) == 0;
        return run({"e2fsck", "-fp", copy.c_str()}) == 0 &&
               run({"resize2fs", copy.c_str(), (size + "M").c_str()}) == 0 &&
               run({"e2fsck", "-fn", copy.c_str()}) == 0;
    };
    auto retained = [&](unsigned size) {
        assert(!fs::exists(scratch));
        assert(fs::file_size(disk) == size * MiB);
        // Check that the resized filesystem is still writable without
        // mounting anything or using privileges on the host.
        std::ofstream("probe") << size << '\n';
        fs::remove("readback");
        assert(run({"debugfs", "-w", "-R", "write probe probe", disk.c_str()}) == 0);
        assert(run({"debugfs", "-R", "dump /probe readback", disk.c_str()}) == 0);
        unsigned actual = 0;
        assert(std::ifstream("readback") >> actual);
        assert(actual == size);
        assert(run({"debugfs", "-w", "-R", "rm probe", disk.c_str()}) == 0);
        assert(run({"e2fsck", "-fn", disk.c_str()}) == 0);
        fs::remove("result");
        assert(run({"debugfs", "-R", "dump /marker result", disk.c_str()}) == 0);
        std::string data;
        std::getline(std::ifstream("result"), data);
        assert(data == "survive-resize");
    };
    fs::create_directory("seed");
    std::ofstream("seed/marker") << "survive-resize\n";
    // Same block size and initial geometry as the bundled data seed.
    assert(run({"mke2fs", "-q", "-t", "ext4", "-F", "-b", "4096", "-d", "seed", disk.c_str(), "32M"}) == 0);
    auto grow = [&] {
        fs::resize_file(disk, 8192 * MiB);
        assert(run({"e2fsck", "-fp", disk.c_str()}) == 0);
        assert(run({"resize2fs", disk.c_str()}) == 0);
        retained(8192);
    };
    grow();
    auto action = [&](const char* op, int fd = -1) { return harmosail::volumeAction(root, image, op, fd); };
    fs::copy_file("seed/marker", image);
    fs::resize_file(image, 4096);
    std::ofstream(image, std::ios::in | std::ios::out).seekp(1024).write("\xe2\xe1\xf5\xe0", 4);
    action("attach");
    action("detach");
    action("attach");
    action("detach");
    struct stat before {
    }, after{};
    assert(!stat(disk.c_str(), &before));
    assert(harmosail::resizeRequiredBytes(root, image) == uint64_t(before.st_blocks) * 512 + 1792 * MiB + 4096);
    rejected([&] { harmosail::resizeRequiredBytes(root, "../bad.erofs"); });
    // An interrupted copy must be removed without touching the original.
    fs::create_directory(scratch);
    std::ofstream(std::string(scratch) + "/harmosail-alpine.ext4") << "incomplete";
    harmosail::discardInterruptedResize(root);
    assert(!fs::exists(scratch));
    auto shrink = [&](unsigned from, unsigned to) {
        harmosail::resizeOverlay(root, image, from, to, resize, never);
    };
    rejected([&] { shrink(4096, 2048); }); // stale request
    rejected([&] { shrink(8192, 3072); });
    rejected([&] { harmosail::resizeOverlay(root, "../bad.erofs", 8192, 2048, resize, never); });
    int held = open(root, O_RDONLY | O_DIRECTORY);
    assert(held >= 0 && !flock(held, LOCK_EX));
    rejected([&] { shrink(8192, 2048); });
    close(held);
    rejected([&] { harmosail::resizeOverlay(root, image, 8192, 2048, resize, [] { return true; }); });
    for (bool reported : {false, true}) {
        rejected([&] {
            harmosail::resizeOverlay(
                root, image, 8192, 2048,
                [&](const std::string& dir, unsigned) {
                    // Even a success signal must not publish a broken filesystem.
                    std::ofstream(dir + "/harmosail-alpine.ext4") << "incomplete";
                    return reported;
                },
                never);
        });
    }
    rejected([&] {
        harmosail::resizeOverlay(
            root, image, 8192, 2048,
            [](const std::string& dir, unsigned) {
                // A valid filesystem of the right size but with a different UUID.
                const auto file = dir + "/harmosail-alpine.ext4";
                fs::resize_file(file, 2048 * MiB);
                return run({"mke2fs", "-q", "-t", "ext4", "-F", "-b", "4096", file.c_str()}) == 0;
            },
            never);
    });
    assert(!stat(disk.c_str(), &after) && before.st_ino == after.st_ino);
    retained(8192);
    auto select = [&](const std::string& status) {
        const auto start = status.find("\"slot\":\"") + 8;
        disk = status.substr(start, status.find('"', start) - start) + "/" + image + ".state.ext4";
    };
    const auto shared = image + ".projects.ext4";
    std::ofstream(shared) << "project";
    action("attach");
    const auto currentProject = [&] { return fs::path(disk).parent_path() / shared; };
    shrink(8192, 2048);
    retained(8192);
    select(action("begin"));
    retained(2048);
    assert(fs::exists(currentProject()) && !fs::exists(shared));
    rejected([&] { action("discard"); });
    select(action("recover")); // interrupted trial
    retained(8192);
    assert(fs::exists(shared));
    action("rollback");
    action("begin");
    select(action("confirm"));
    retained(2048);
    rejected([&] { shrink(2048, 8192); });
    action("rollback");
    action("begin");
    select(action("confirm"));
    retained(8192);
    action("discard");
    for (unsigned target : {4096, 2048, 8192, 2048}) {
        auto original = disk;
        auto from = fs::file_size(disk) / MiB;
        shrink(from, target);
        retained(from);
        action("begin");
        select(action("confirm"));
        assert(!fs::equivalent(disk, original));
        retained(target);
        action("discard");
        assert(!fs::exists(original));
    }
    const auto project = currentProject();
    std::string content;
    assert((std::ifstream(project) >> content) && content == "project");
    fs::remove(project);
    assert(run({"mke2fs", "-q", "-F", "-t", "ext4", "-d", "seed", project.c_str(), "256M"}) == 0);
    action("attach");
    int archive = open("backup", O_RDWR | O_CREAT | O_EXCL, 0600);
    assert(archive >= 0);
    action("export", archive);
    auto length = lseek(archive, 0, SEEK_END);
    assert(length > 0 && lseek(archive, 0, SEEK_SET) == 0);
    action("import", archive);
    action("begin");
    auto restored = action("confirm");
    select(restored);
    retained(2048);
    assert(restored.find("\"attached\":false") != std::string::npos);
    assert(!fs::equivalent(project, fs::path(disk).parent_path() / (image + ".projects.ext4")));
    action("discard");
    assert(ftruncate(archive, length - 4) == 0 && lseek(archive, 0, SEEK_SET) == 0);
    rejected([&] { action("import", archive); });
    close(archive);
    select(action("recover"));
    retained(2048);
    std::ofstream(image + ".volumes") << "corrupt";
    rejected([&] { action("recover"); });
    retained(2048);
    std::puts("PASS: staged resize, interruption, backup, recovery and rollback");
}
