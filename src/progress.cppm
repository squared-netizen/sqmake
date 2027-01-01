// SPDX-License-Identifier: MIT
//
// sqmake.progress: what a build says as it runs (docs/spec.md §6.1).
//
// To a file or another program, and with --verbose: a line for each command,
// "[3/109] cxx src/a.cpp". In a terminal: one line, written over as the
// build goes, never longer than the terminal is wide (a phone's is narrow,
// and turns), with what the commands say printed whole above it.

module;

#include <stdio.h>
#include <sys/ioctl.h>
#include <unistd.h>

export module sqmake.progress;

import std;

export namespace sqmake {

/// `text` in at most `columns`, its end cut off. Columns are characters:
/// UTF-8's following bytes take none.
inline std::string cut(std::string_view text, std::size_t columns) {
    std::size_t at = 0, used = 0;
    while (at < text.size()) {
        std::size_t next = at + 1;
        while (next < text.size() && (static_cast<unsigned char>(text[next]) & 0xC0) == 0x80) ++next;
        if (used == columns) break;
        ++used;
        at = next;
    }
    return std::string(text.substr(0, at));
}

/// The one line: [####------] 12/109 native_code.cpp. `text` is a target's
/// description ("cxx src/a.cpp", "module a.b src/b.cppm", "link app"), said
/// whole when it fits, else by its file or module alone.
inline std::string progress_line(std::size_t done, std::size_t total, std::string_view text, std::size_t columns) {
    const std::string count = std::format("{}/{}", done, total);
    std::string line;
    if (columns >= 30) {
        const std::size_t cells = std::clamp<std::size_t>(columns / 5, 8, 20);
        const std::size_t full = total == 0 ? cells : std::min(cells, done * cells / total);
        line = "[" + std::string(full, '#') + std::string(cells - full, '-') + "] ";
    }
    line += count + " ";
    if (line.size() + text.size() > columns) {
        if (text.starts_with("module ")) text = text.substr(7, text.find(' ', 7) - 7);
        else if (const std::size_t slash = text.rfind('/'); slash != std::string_view::npos) text = text.substr(slash + 1);
    }
    return cut(line + std::string(text), columns);
}

class Progress {
public:
    Progress(std::FILE* out, bool one_line, bool quiet) : out_(out), one_line_(one_line), quiet_(quiet) {}
    Progress(const Progress&) = delete;
    ~Progress() { clear(); }

    /// Whether `out` is a terminal that can write over a line.
    static bool can_be_one_line(std::FILE* out) {
        const char* term = std::getenv("TERM");
        return ::isatty(::fileno(out)) != 0 && term != nullptr && *term != '\0' && std::string_view(term) != "dumb";
    }
    [[nodiscard]] bool one_line() const noexcept { return one_line_; }

    /// A command starts, the nth of `total`.
    void start(std::size_t n, std::size_t total, std::string_view text, std::string_view note = {}) {
        if (quiet_) return;
        if (!one_line_) {
            std::println(out_, "[{}/{}] {}{}", n, total, text, note);
            return;
        }
        text_ = text;
    }
    /// How far along it is: `done` commands of the `total` it has to run.
    void at(std::size_t done, std::size_t total) {
        if (quiet_ || !one_line_ || total == 0) return;
        const std::string line = progress_line(done, total, text_, columns());
        if (line == shown_) return;
        std::print(out_, "\r{}\x1b[K", line);
        std::fflush(out_);
        shown_ = line;
    }
    /// Text of a command's, or sqmake's: whole, above the line.
    void say(std::string_view text) {
        if (text.empty()) return;
        clear();
        std::print(out_, "{}", text);
        if (one_line_ && !text.ends_with('\n')) std::println(out_);
        if (one_line_) std::fflush(out_);
    }
    /// The line taken away: for what is not this one's to print.
    void clear() {
        if (shown_.empty()) return;
        std::print(out_, "\r\x1b[K");
        std::fflush(out_);
        shown_.clear();
    }

private:
    /// Asked each time: a phone turned is a terminal resized. One less than
    /// there are, so that no terminal wraps after the last.
    std::size_t columns() const {
        winsize size{};
        if (::ioctl(::fileno(out_), TIOCGWINSZ, &size) != 0 || size.ws_col < 2) return 79;
        return static_cast<std::size_t>(size.ws_col - 1);
    }

    std::FILE* out_;
    bool one_line_, quiet_;
    std::string text_, shown_;
};

}  // namespace sqmake
