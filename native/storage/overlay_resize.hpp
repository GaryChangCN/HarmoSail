// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <cstdint>
#include <functional>
#include <string>

namespace harmosail {
// A resize boot sees the copy as its only root volume. The callback must
// return only after the guest and all of its block I/O have stopped.
using ResizeBoot = std::function<bool(const std::string& scratch, unsigned targetMiB)>;
using ResizeCancel = std::function<bool()>;
void discardInterruptedResize(const std::string& filesDir);
uint64_t resizeRequiredBytes(const std::string& filesDir, const std::string& image);
std::string volumeAction(const std::string& filesDir, const std::string& image, const std::string& action,
                         int file = -1);
void resizeOverlay(const std::string& filesDir, const std::string& image, unsigned fromMiB, unsigned targetMiB,
                   const ResizeBoot& boot, const ResizeCancel& cancelled);
} // namespace harmosail
