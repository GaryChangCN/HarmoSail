// SPDX-License-Identifier: GPL-2.0-only
#include "console_screen.hpp"
#include <cassert>

int main() {
    harmosail::ConsoleScreen screen(3, 20);
    screen.write("loading 100 bytes\r5%\x1b[");
    screen.write("K\r100%\r\n$ ");
    assert(screen.snapshot() == "100%\n$ ");
    screen.write("ax\bZ\x1b[6");
    screen.write("n");
    assert(screen.snapshot() == "100%\n$ aZ");
    assert(screen.takeReplies() == "\x1b[2;5R");
    screen.write("\r\n\xe4\xb8");
    screen.write("\xad文\x1b[6n");
    assert(screen.takeReplies() == "\x1b[3;5R");
    screen.write("\r\nend");
    assert(screen.snapshot() == "100%\n$ aZ\n中文\nend");
    screen.write("\x1b[?1049h\x1b[Htop");
    assert(screen.snapshot() == "top");
    screen.write("\x1b[?1049l");
    assert(screen.snapshot() == "100%\n$ aZ\n中文\nend");
    screen.write("\r\na\r\nb\r\nc");
    assert(screen.snapshot().find("中文\nend") != std::string::npos);
    screen.write("\x1b[3J\x1b[2J\x1b[H$ ");
    assert(screen.snapshot() == "$ ");
    screen.write("\x1b]52;c;bmV2ZXI=\a");
    assert(screen.takeReplies().empty() && screen.snapshot() == "$ ");
    harmosail::ConsoleScreen color(2, 16);
    color.write("x\x1b[1;38;2;17;34;51;48;2;68;85;102m中");
    color.write("文\x1b[0m!\r\n2\r\n3");
    auto runs = color.styledSnapshot();
    assert(runs.size() == 3 && runs[0].text == "x" && runs[1].text == "中文");
    const harmosail::TerminalStyle expected{0x112233, 0x445566, true};
    assert(runs[1].style == expected && runs[2].style == harmosail::TerminalStyle{});
    assert(runs[2].text == "!\n2\n3");
    color.write("\r\x1b[38;5;196m9\x1b[0m");
    assert(color.styledSnapshot().back().style.foreground == 0xff0000);
    assert(color.snapshot() == "x中文!\n2\n9");
    color.write("\x1b[2J\x1b[H\x1b[44m\x1b[K");
    assert(color.styledSnapshot().back().style.background >= 0);
    for (int i = 0; i < 4000; ++i) screen.write("123456789012345678\r\n");
    assert(screen.snapshot().size() <= 48000 + 3 * 21);
}
