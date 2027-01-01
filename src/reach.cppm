// SPDX-License-Identifier: MIT
//
// sqmake.reach: how many files see each interface (docs/spec.md §5.6).
//
// A module's source reaches every file that imports it, and every file that
// imports one of those: what a change to it can compile again. A number that
// jumps is a new import in the wrong place: a check says so while it is easy
// to move.

export module sqmake.reach;

import std;
import sqmake.graph;

export namespace sqmake {

/// An interface's source, and the compiles that see it, itself not counted.
struct Reach {
    std::string source;
    std::size_t files = 0;
};

/// Every interface the build has but std, those that reach the most first.
inline std::vector<Reach> reaches(const Graph& graph) {
    const std::vector<Target>& targets = graph.targets();
    std::vector<std::vector<std::size_t>> users(targets.size());  // of each module: the compiles that import it
    for (std::size_t i = 0; i < targets.size(); ++i) {
        if (targets[i].source.empty()) continue;
        for (const std::string& in : targets[i].inputs)
            if (const auto m = graph.maker(in); m && targets[*m].bmi == in) users[*m].push_back(i);
    }
    std::vector<Reach> out;
    for (std::size_t m = 0; m < targets.size(); ++m) {
        if (targets[m].bmi.empty() || targets[m].module == "std") continue;
        std::set<std::size_t> seen;
        std::vector<std::size_t> next = users[m];
        while (!next.empty()) {
            const std::size_t i = next.back();
            next.pop_back();
            if (seen.insert(i).second) next.insert(next.end(), users[i].begin(), users[i].end());
        }
        out.push_back({targets[m].source, seen.size()});
    }
    std::ranges::sort(out, [](const Reach& a, const Reach& b) { return std::tie(b.files, a.source) < std::tie(a.files, b.source); });
    return out;
}

/// As `sqmake reach` prints it: a line each, "109 src/a.cppm".
inline std::string reach_text(const std::vector<Reach>& all) {
    std::string out;
    for (const Reach& r : all) out += std::format("{} {}\n", r.files, r.source);
    return out;
}
inline std::map<std::string, std::size_t> read_reach(std::string_view text) {
    std::map<std::string, std::size_t> out;
    for (const auto part : text | std::views::split('\n')) {
        const std::string_view line(part.begin(), part.end());
        std::size_t n = 0;
        const auto r = std::from_chars(line.data(), line.data() + line.size(), n);
        if (r.ec == std::errc() && r.ptr < line.data() + line.size() && *r.ptr == ' ')
            out[std::string(line.substr(static_cast<std::size_t>(r.ptr - line.data()) + 1))] = n;
    }
    return out;
}

/// An interface that reaches many more files than it did: 20 more at least,
/// and a quarter more. A build that only grew by a few files says nothing.
struct Grew {
    std::string source;
    std::size_t was = 0, is = 0;
};
inline std::vector<Grew> grew(const std::map<std::string, std::size_t>& before, const std::vector<Reach>& now) {
    std::vector<Grew> out;
    for (const Reach& r : now)
        if (const auto it = before.find(r.source); it != before.end() && r.files >= it->second + 20 && r.files * 4 >= it->second * 5)
            out.push_back({r.source, it->second, r.files});
    std::ranges::sort(out, [](const Grew& a, const Grew& b) { return std::tuple(b.is - b.was, a.source) < std::tuple(a.is - a.was, b.source); });
    return out;
}

}  // namespace sqmake
