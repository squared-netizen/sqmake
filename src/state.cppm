// SPDX-License-Identifier: MIT
//
// sqmake.state: what sqmake learns between builds (docs/spec.md §2.2), in
// one small file in the build folder: for each target that last built
// cleanly, its command's hash, what each file it was made from held, and
// what the modules it imports were made from.
//
//   sqmake state 2
//   f <sha256> <time> <size> <file>     what a file held, and when it was read
//   v <sum> <file>                      one state of one file; the first is 0
//   t <hash> <kept> <read> <imported> <output>
//                                       a target: its command's hash; 1 when a
//                                       later change was found not to matter to
//                                       it and it was left alone; the states of
//                                       what it read and of what its modules
//                                       were made from (numbers: 3-9,12; - none)
//
// A target that fails, or never ran, has no line: it builds next time.
// Read whole, written whole (to a part file renamed into place).
//
// Beside it, seen/<sum>: the text of each module's source as it was last
// compiled against, for what changed since.

export module sqmake.state;

import std;
import sqmake.files;
import sqmake.sha256;

export namespace sqmake {

/// One state of one file: a number the state gives it.
using VersionId = std::uint32_t;

struct Record {
    std::uint64_t hash = 0;
    std::vector<VersionId> read;      // its inputs and the headers it read
    std::vector<VersionId> imported;  // its modules' sources, headers and commands, sorted
    bool kept = false;                // left alone over a change since its command last ran
};

struct Version {
    std::string file;
    std::uint64_t sum = 0;
    auto operator<=>(const Version&) const = default;
};

namespace statedetail {
/// Sorted numbers as 3-9,12, and as they are when they are not sorted.
inline std::string numbers(const std::vector<VersionId>& ids) {
    if (ids.empty()) return "-";
    std::string out;
    for (std::size_t i = 0; i < ids.size();) {
        std::size_t k = i;
        while (k + 1 < ids.size() && ids[k + 1] == ids[k] + 1) ++k;
        if (!out.empty()) out += ',';
        out += std::to_string(ids[i]);
        if (k > i) out += '-' + std::to_string(ids[k]);
        i = k + 1;
    }
    return out;
}
inline std::optional<std::vector<VersionId>> read_numbers(std::string_view s, std::size_t limit) {
    std::vector<VersionId> out;
    if (s == "-") return out;
    const char* p = s.data();
    const char* const end = p + s.size();
    while (p < end) {
        VersionId a = 0, b = 0;
        auto r = std::from_chars(p, end, a);
        if (r.ec != std::errc()) return std::nullopt;
        b = a;
        if (r.ptr < end && *r.ptr == '-') r = std::from_chars(r.ptr + 1, end, b);
        if (r.ec != std::errc() || b < a || b >= limit) return std::nullopt;
        for (VersionId i = a; i <= b; ++i) out.push_back(i);
        p = r.ptr;
        if (p < end && *p++ != ',') return std::nullopt;
    }
    return out;
}
/// The next word of a line, taken off it.
inline std::string_view word(std::string_view& line) {
    const std::size_t space = line.find(' ');
    const std::string_view w = line.substr(0, space);
    line.remove_prefix(space == std::string_view::npos ? line.size() : space + 1);
    return w;
}
template <typename T>
bool number(std::string_view s, T& out, int base = 10) {
    const auto r = std::from_chars(s.data(), s.data() + s.size(), out, base);
    return r.ec == std::errc() && r.ptr == s.data() + s.size();
}
inline bool digest(std::string_view hex, Digest& out) {
    if (hex.size() != 64) return false;
    for (std::size_t i = 0; i < 32; ++i) {
        std::uint8_t b = 0;
        if (!number(hex.substr(i * 2, 2), b, 16)) return false;
        out[i] = static_cast<std::byte>(b);
    }
    return true;
}
}  // namespace statedetail

class State {
public:
    State() = default;
    State(State&&) = default;
    State& operator=(State&&) = default;  // versions_ points into ids_: a copy's would not
    /// The state file read; what it says of files goes to `files`.
    static State load(const std::filesystem::path& file, Files& files) {
        using namespace statedetail;
        State s;
        s.file_ = file;
        std::ifstream in(file, std::ios::binary);
        std::string text;
        if (!std::getline(in, text) || text != "sqmake state 2") return s;
        while (std::getline(in, text)) {
            std::string_view line = text;
            const std::string_view kind = word(line);
            if (kind == "f") {
                FileFact f;
                if (!digest(word(line), f.sum) || !number(word(line), f.time) || !number(word(line), f.size)) continue;
                files.remember(std::string(line), f);
            } else if (kind == "v") {
                // Every one, in order: a target's numbers count them.
                std::uint64_t sum = 0;
                if (!number(word(line), sum, 16)) return empty(file);
                if (s.version(std::string(line), sum) + 1 != s.versions_.size()) return empty(file);
            } else if (kind == "t") {
                Record r;
                int kept = 0;
                if (!number(word(line), r.hash, 16) || !number(word(line), kept)) continue;
                auto read = read_numbers(word(line), s.versions_.size());
                auto imported = read_numbers(word(line), s.versions_.size());
                if (!read || !imported) continue;
                r.kept = kept != 0;
                r.read = std::move(*read);
                r.imported = std::move(*imported);
                s.records_[std::string(line)] = std::move(r);
            }
        }
        return s;
    }

    const Record* find(const std::string& output) const {
        auto it = records_.find(output);
        return it == records_.end() ? nullptr : &it->second;
    }
    void forget(const std::string& output) { records_.erase(output); }
    void set(const std::string& output, Record r) { records_[output] = std::move(r); }

    /// The number of one state of a file.
    VersionId version(const std::string& file, std::uint64_t sum) {
        const auto [it, added] = ids_.try_emplace(Version{file, sum}, static_cast<VersionId>(versions_.size()));
        if (added) versions_.push_back(&it->first);
        return it->second;
    }
    const Version& at(VersionId id) const { return *versions_[id]; }

    /// A module's source kept as it is now, for what changes later; the text
    /// is kept under the sum it has, so a file edited meanwhile is not taken
    /// for what was compiled.
    void keep_text(const std::string& path) const {
        std::ifstream in(path, std::ios::binary);
        if (!in) return;
        const std::string text((std::istreambuf_iterator<char>(in)), {});
        Sha256 h;
        h.update(text);
        const std::filesystem::path to = text_path(short_sum(h.finish()));
        std::error_code ec;
        if (std::filesystem::exists(to, ec)) return;
        std::filesystem::create_directories(to.parent_path(), ec);
        const std::string part = to.string() + ".part";
        std::ofstream(part, std::ios::binary) << text;
        std::filesystem::rename(part, to, ec);
    }
    bool has_text(std::uint64_t sum) const {
        std::error_code ec;
        return std::filesystem::exists(text_path(sum), ec);
    }
    std::optional<std::string> text(std::uint64_t sum) const {
        std::ifstream in(text_path(sum), std::ios::binary);
        if (!in) return std::nullopt;
        return std::string((std::istreambuf_iterator<char>(in)), {});
    }

    /// Written whole: only what a target still says, numbered by file, so
    /// that the many that import the same modules say so in a few ranges.
    bool save(const Files& files) const {
        std::error_code ec;
        std::filesystem::create_directories(file_.parent_path(), ec);
        const auto part = file_.string() + ".part";
        {
            std::ofstream out(part, std::ios::binary | std::ios::trunc);
            if (!out) return false;
            out << "sqmake state 2\n";
            std::vector<bool> said(versions_.size());
            for (const auto& [output, r] : records_) {
                for (const VersionId v : r.read) said[v] = true;
                for (const VersionId v : r.imported) said[v] = true;
            }
            std::vector<VersionId> renumbered(versions_.size());
            std::set<std::string_view> paths;
            std::string lines;
            VersionId next = 0;
            for (const auto& [version, id] : ids_) {
                if (!said[id]) continue;
                renumbered[id] = next++;
                paths.insert(version.file);
                lines += std::format("v {:016x} {}\n", version.sum, version.file);
            }
            for (const auto& [path, f] : files.facts())
                if (paths.contains(path)) out << std::format("f {} {} {} {}\n", to_hex(f.sum), f.time, f.size, path);
            out << lines;
            const auto numbers = [&](const std::vector<VersionId>& ids) {
                std::vector<VersionId> now;
                for (const VersionId v : ids) now.push_back(renumbered[v]);
                std::ranges::sort(now);
                return statedetail::numbers(now);
            };
            for (const auto& [output, r] : records_)
                out << std::format("t {:016x} {} {} {} {}\n", r.hash, r.kept ? 1 : 0, numbers(r.read), numbers(r.imported), output);
            if (!out.flush()) return false;
        }
        std::filesystem::rename(part, file_, ec);
        return !ec;
    }

    /// The kept texts no target was compiled against any more, removed.
    void tidy() const {
        std::set<std::string> wanted;
        for (const auto& [output, r] : records_)
            for (const VersionId v : r.imported) wanted.insert(std::format("{:016x}", at(v).sum));
        std::error_code ec;
        for (const auto& f : std::filesystem::directory_iterator(file_.parent_path() / "seen", ec))
            if (!wanted.contains(f.path().filename().string())) std::filesystem::remove(f.path(), ec);
    }

private:
    static State empty(const std::filesystem::path& file) {
        State s;
        s.file_ = file;
        return s;
    }
    std::filesystem::path text_path(std::uint64_t sum) const { return file_.parent_path() / "seen" / std::format("{:016x}", sum); }

    std::filesystem::path file_;
    std::map<std::string, Record> records_;
    std::map<Version, VersionId> ids_;
    std::vector<const Version*> versions_;  // by number; a map's keys stay where they are
};

/// The inputs a dependency file (make syntax, as clang -MMD writes it)
/// names: everything after the first unescaped colon, "\ " a space,
/// backslash-newline a continuation.
inline std::optional<std::vector<std::string>> read_depfile(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return std::nullopt;
    const std::string text((std::istreambuf_iterator<char>(in)), {});
    std::vector<std::string> deps;
    std::string word;
    bool after_colon = false;
    auto flush = [&] {
        if (!word.empty() && after_colon) deps.push_back(word);
        word.clear();
    };
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '\\' && i + 1 < text.size()) {
            const char n = text[i + 1];
            if (n == '\n' || (n == '\r' && i + 2 < text.size() && text[i + 2] == '\n')) {
                flush();
                i += n == '\n' ? 1 : 2;
                continue;
            }
            if (n == ' ' || n == '#' || n == '\\') {
                word += n;
                ++i;
                continue;
            }
        }
        if (c == ':' && !after_colon && (i + 1 == text.size() || text[i + 1] == ' ' || text[i + 1] == '\n' || text[i + 1] == '\t')) {
            word.clear();
            after_colon = true;
            continue;
        }
        if (c == ' ' || c == '\t' || c == '\r') {
            flush();
            continue;
        }
        if (c == '\n') {
            flush();
            // A second rule (-MP's empty rules for each header): its target
            // was already listed as an input.
            break;
        }
        word += c;
    }
    flush();
    return deps;
}

}  // namespace sqmake
