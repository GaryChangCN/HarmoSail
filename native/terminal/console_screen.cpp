// SPDX-License-Identifier: GPL-2.0-only
#include "console_screen.hpp"
#include <vterm.h>
#include <algorithm>
#include <deque>
#include <utility>
#include <stdexcept>

namespace harmosail {
namespace {
constexpr size_t historyLimit = 48000;

// Scrollback callbacks supply Unicode cells, including a gap after wide characters.
void appendScalar(std::string& text, uint32_t cp) {
    if (cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) cp = 0xfffd;
    if (cp < 0x80) { text.push_back(static_cast<char>(cp)); return; }
    if (cp < 0x800) text.push_back(static_cast<char>(0xc0 | (cp >> 6)));
    else {
        if (cp < 0x10000) text.push_back(static_cast<char>(0xe0 | (cp >> 12)));
        else {
            text.push_back(static_cast<char>(0xf0 | (cp >> 18)));
            text.push_back(static_cast<char>(0x80 | ((cp >> 12) & 63)));
        }
        text.push_back(static_cast<char>(0x80 | ((cp >> 6) & 63)));
    }
    text.push_back(static_cast<char>(0x80 | (cp & 63)));
}

using Runs = std::vector<TerminalRun>;

std::string& nextText(Runs& runs, TerminalStyle style = {}) {
    if (runs.empty() || !(runs.back().style == style)) runs.push_back({{}, style});
    return runs.back().text;
}

int rgb(VTermScreen* screen, VTermColor color) {
    if (VTERM_COLOR_IS_DEFAULT_FG(&color) || VTERM_COLOR_IS_DEFAULT_BG(&color)) return -1;
    vterm_screen_convert_color_to_rgb(screen, &color);
    return color.rgb.red << 16 | color.rgb.green << 8 | color.rgb.blue;
}

Runs renderLine(VTermScreen* screen, const VTermScreenCell* cells, int count) {
    Runs line;
    int padding = 0;
    for (int i = 0; i < count; ++i) {
        const auto& cell = cells[i];
        if (cell.chars[0] == UINT32_MAX) continue;
        TerminalStyle style{rgb(screen, cell.fg), rgb(screen, cell.bg), cell.attrs.bold != 0};
        if (cell.attrs.reverse) {
            if (style.foreground < 0) style.foreground = 0xdbe8de;
            if (style.background < 0) style.background = 0x101815;
            std::swap(style.foreground, style.background);
        }
        if (!cell.chars[0] && style.background < 0) { ++padding; continue; }
        if (padding) {
            nextText(line).append(padding, ' ');
            padding = 0;
        }
        auto& text = nextText(line, style);
        if (!cell.chars[0]) text += ' ';
        for (auto cp : cell.chars) {
            if (!cp) break;
            appendScalar(text, cp);
        }
    }
    return line;
}

void appendRuns(Runs& to, const Runs& from) {
    for (const auto& run : from) nextText(to, run.style) += run.text;
}

}

struct ConsoleScreen::Terminal {
    int rows, cols;
    std::unique_ptr<VTerm, decltype(&vterm_free)> vt;
    VTermScreen* screen;
    std::deque<Runs> history;
    size_t historyBytes = 0;
    bool alternate = false;
    std::string replies;
    VTermScreenCallbacks callbacks{};

    Terminal(int height, int width)
        : rows(height), cols(width), vt(vterm_new(rows, cols), vterm_free),
          screen(vterm_obtain_screen(vt.get())) {
        callbacks.sb_pushline = [](int count, const VTermScreenCell* cells, void* user) {
            auto& self = *static_cast<Terminal*>(user);
            Runs line = renderLine(self.screen, cells, count);
            nextText(line) += '\n';
            for (const auto& run : line) self.historyBytes += run.text.size();
            self.history.push_back(std::move(line));
            while (self.historyBytes > historyLimit) {
                for (const auto& run : self.history.front()) self.historyBytes -= run.text.size();
                self.history.pop_front();
            }
            return 1;
        };
        callbacks.sb_clear = [](void* user) {
            auto& self = *static_cast<Terminal*>(user);
            self.history.clear();
            self.historyBytes = 0;
            return 1;
        };
        callbacks.settermprop = [](VTermProp prop, VTermValue* value, void* user) {
            if (prop == VTERM_PROP_ALTSCREEN) static_cast<Terminal*>(user)->alternate = value->boolean;
            return 1;
        };
        vterm_set_utf8(vt.get(), 1);
        vterm_screen_enable_altscreen(screen, 1);
        vterm_screen_set_callbacks(screen, &callbacks, this);
        vterm_output_set_callback(vt.get(), [](const char* bytes, size_t size, void* user) {
            auto& replies = static_cast<Terminal*>(user)->replies;
            if (size <= 4096 - replies.size()) replies.append(bytes, size);
        }, this);
        vterm_screen_reset(screen, 1);
        // Keep the sixteen named ANSI colors legible on the mobile dark theme.
        constexpr unsigned palette[] = {
            0x202724, 0xf07878, 0x8fd7a3, 0xe7c475, 0x84afff, 0xd398e7, 0x80d4cf, 0xdbe8de,
            0x87988e, 0xff9595, 0xabefbb, 0xffdd94, 0xa4c9ff, 0xeab4fb, 0xa2eeea, 0xf3faf6
        };
        for (int i = 0; i < 16; ++i) {
            VTermColor color;
            vterm_color_rgb(&color, palette[i] >> 16, (palette[i] >> 8) & 255, palette[i] & 255);
            vterm_state_set_palette_color(vterm_obtain_state(vt.get()), i, &color);
        }
    }
};

ConsoleScreen::ConsoleScreen(int rows, int cols) {
    if (rows < 1 || rows > 200 || cols < 1 || cols > 500)
        throw std::invalid_argument("Invalid console dimensions");
    terminal_ = std::make_unique<Terminal>(rows, cols);
}
ConsoleScreen::~ConsoleScreen() = default;

void ConsoleScreen::write(std::string_view input) {
    while (!input.empty()) {
        const auto size = std::min<size_t>(input.size(), 4096);
        vterm_input_write(terminal_->vt.get(), input.data(), size);
        input.remove_prefix(size);
    }
}

std::vector<TerminalRun> ConsoleScreen::styledSnapshot() const {
    const auto& t = *terminal_;
    Runs result;
    if (!t.alternate) {
        for (const auto& line : t.history) appendRuns(result, line);
    }
    VTermPos cursor;
    vterm_state_get_cursorpos(vterm_obtain_state(t.vt.get()), &cursor);
    std::vector<VTermScreenCell> cells(t.cols);
    int last = -1;
    for (int row = 0; row < t.rows; ++row) {
        for (int col = 0; col < t.cols; ++col)
            vterm_screen_get_cell(t.screen, {row, col}, &cells[col]);
        auto line = renderLine(t.screen, cells.data(), t.cols);
        if (line.empty() && row > cursor.row) continue;
        if (row > 0) nextText(result).append(last < 0 ? row : row - last, '\n');
        appendRuns(result, line);
        last = row;
    }
    return result;
}

std::string ConsoleScreen::snapshot() const {
    std::string text;
    for (const auto& run : styledSnapshot()) text += run.text;
    return text;
}

std::string ConsoleScreen::takeReplies() {
    std::string result;
    result.swap(terminal_->replies);
    return result;
}
}
