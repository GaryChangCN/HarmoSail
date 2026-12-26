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
        for (auto arg : args) argv[n++] = arg;
        execvp(argv[0], const_cast<char* const*>(argv));
        _exit(127);
    }
    int status;
    assert(waitpid(child, &status, 0) == child && WIFEXITED(status));
    return WEXITSTATUS(status);
}

static void rejected(const std::function<void()>& action) {
    try { action(); } catch (const std::exception&) { return; }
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
        ~Cleanup() { fs::current_path(original); fs::remove_all(temp); }
    } cleanup{old, root};
    const std::string image = "harmosail-vm-test.erofs";
    const std::string disk = image + ".state.ext4";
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
        for (const auto& file : fs::directory_iterator("."))
            if (file.path().extension() == ".ext4") assert(file.path().filename() == disk);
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
    struct stat before{}, after{};
    assert(!stat(disk.c_str(), &before));
    assert(harmosail::resizeRequiredBytes(root, image) == uint64_t(before.st_blocks) * 512 + 1792 * MiB);
    rejected([&] { harmosail::resizeRequiredBytes(root, "../bad.erofs"); });
    // An interrupted copy must be removed without touching the original.
    fs::create_directory(scratch);
    std::ofstream(std::string(scratch) + "/harmosail-alpine.ext4") << "incomplete";
    harmosail::discardInterruptedResize(root);
    assert(!fs::exists(scratch));
    auto shrink = [&](unsigned from, unsigned to) {
        harmosail::shrinkOverlay(root, image, from, to, resize, never);
    };
    rejected([&] { shrink(4096, 2048); }); // stale request
    rejected([&] { shrink(8192, 3072); });
    rejected([&] { harmosail::shrinkOverlay(root, "../bad.erofs", 8192, 2048, resize, never); });
    int held = open(root, O_RDONLY | O_DIRECTORY);
    assert(held >= 0 && !flock(held, LOCK_EX));
    rejected([&] { shrink(8192, 2048); });
    close(held);
    rejected([&] { harmosail::shrinkOverlay(root, image, 8192, 2048, resize, [] { return true; }); });
    for (bool reported : {false, true}) {
        rejected([&] {
            harmosail::shrinkOverlay(root, image, 8192, 2048, [&](const std::string& dir, unsigned) {
                // Even a success signal must not publish a broken filesystem.
                std::ofstream(dir + "/harmosail-alpine.ext4") << "incomplete";
                return reported;
            }, never);
        });
    }
    rejected([&] {
        harmosail::shrinkOverlay(root, image, 8192, 2048, [](const std::string& dir, unsigned) {
            // A valid filesystem of the right size but with a different UUID.
            const auto file = dir + "/harmosail-alpine.ext4";
            fs::resize_file(file, 2048 * MiB);
            return run({"mke2fs", "-q", "-t", "ext4", "-F", "-b", "4096", file.c_str()}) == 0;
        }, never);
    });
    assert(!stat(disk.c_str(), &after) && before.st_ino == after.st_ino);
    retained(8192);
    for (unsigned cycle = 0; cycle < 2; ++cycle) {
        shrink(8192, 4096);
        retained(4096);
        shrink(4096, 2048);
        retained(2048);
        grow();
    }
    shrink(8192, 2048);
    retained(2048);
    grow();
    std::puts("PASS: cold shrink, grow, cancellation, stale size, locking, interruption and preserved file");
}
