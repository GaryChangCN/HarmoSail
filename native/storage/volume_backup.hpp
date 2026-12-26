// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <string>
namespace harmosail {
// Only trusted local paths are used. Archive contents never supply filenames.
void exportVolumes(int directory, const std::string& image, int output);
void importVolumes(int directory, const std::string& image, int input);
} // namespace harmosail
