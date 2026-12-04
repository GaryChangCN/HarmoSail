// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace harmosail {
struct TerminalStyle {
    int foreground = -1;
    int background = -1;
    bool bold = false;
    bool operator==(const TerminalStyle& other) const {
        return foreground == other.foreground && background == other.background && bold == other.bold;
    }
};

struct TerminalRun {
    std::string text;
    TerminalStyle style;
};

class ConsoleScreen {
public:
    ConsoleScreen(int rows = 30, int cols = 160);
    ~ConsoleScreen();
    void write(std::string_view input);
    std::vector<TerminalRun> styledSnapshot() const;
    std::string snapshot() const;
    std::string takeReplies();
private:
    struct Terminal;
    std::unique_ptr<Terminal> terminal_;
};
}
