// SPDX-License-Identifier: MIT
//
// sqmake.used: what a compile used of the modules it imports, and whether a
// change to one can matter to it (docs/spec.md §5.5).
//
// clang says which lines of each module's source a compile read the
// declarations of (-dump-minimization-hints). When an interface changes, a
// source that makes no module itself is compiled again only when
//
//   - a line it read is not now, at the same line number, what it was
//     (so its debug information's line numbers stay right too);
//   - a name the module did not declare before, or declared otherwise, is
//     said in the source, its headers, or the lines it read: an overload, a
//     specialization, a better match may now be found;
//   - the change is of a kind this does not follow: a macro, a module's
//     initializer, a declaration made by a macro. Then everything that
//     imports the module is compiled again.
//
// Comments and the space at the end of a line are no change.

export module sqmake.used;

import std;
import sq.data;
import sqmake.scan;

export namespace sqmake {

/// Lines `from` to `to` of a file, the first 1.
struct LineRange {
    std::uint32_t from = 0, to = 0;
    bool operator==(const LineRange&) const = default;
};

/// What a compile read of other files: each by the name its module was
/// compiled from, its ranges in order.
using Used = std::map<std::string, std::vector<LineRange>>;

/// Everything a change to one interface's source can touch.
struct Change {
    std::vector<LineRange> lines;    // not the same, line for line, as they were
    std::set<std::string> names;     // declared now and not, or not so, before
    bool everything = false;         // nothing said about it can be relied on
    bool whole_file = false;         // what it includes changed: every line of it may mean something else
    std::string reason;              // why `everything`
};

/// The modules a text can name: their sources' text, found by module.
using TextOf = std::function<const std::string*(const std::string& module)>;

namespace useddetail {

/// The text with its comments blanked: spaces in their place, line breaks
/// kept, strings kept.
inline std::string without_comments(std::string_view s) {
    std::string out(s);
    for (std::size_t i = 0; i < out.size(); ++i) {
        const char c = out[i];
        if (c == '/' && i + 1 < out.size() && out[i + 1] == '/') {
            while (i < out.size() && out[i] != '\n') out[i++] = ' ';
        } else if (c == '/' && i + 1 < out.size() && out[i + 1] == '*') {
            out[i] = out[i + 1] = ' ';
            for (i += 2; i < out.size() && !(out[i] == '*' && i + 1 < out.size() && out[i + 1] == '/'); ++i)
                if (out[i] != '\n') out[i] = ' ';
            if (i < out.size()) out[i] = out[i + 1] = ' ', ++i;
        } else if (c == 'R' && i + 1 < out.size() && out[i + 1] == '"') {
            const std::size_t open = out.find('(', i);
            if (open == std::string::npos) continue;
            const std::string close = ")" + out.substr(i + 2, open - i - 2) + "\"";
            const std::size_t end = out.find(close, open);
            i = end == std::string::npos ? out.size() : end + close.size() - 1;
        } else if (c == '"' || (c == '\'' && !(i > 0 && std::isxdigit(static_cast<unsigned char>(out[i - 1]))))) {
            for (++i; i < out.size() && out[i] != c && out[i] != '\n'; ++i)
                if (out[i] == '\\') ++i;
        }
    }
    return out;
}

inline std::vector<std::string_view> lines_of(std::string_view s) {
    std::vector<std::string_view> out;
    for (std::size_t at = 0; at <= s.size();) {
        std::size_t end = s.find('\n', at);
        if (end == std::string_view::npos) end = s.size();
        std::string_view line = s.substr(at, end - at);
        while (!line.empty() && std::isspace(static_cast<unsigned char>(line.back()))) line.remove_suffix(1);
        out.push_back(line);
        at = end + 1;
    }
    return out;
}

inline bool is_word(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }

/// A declaration's tokens: words (with numbers), strings as "", and every
/// other character alone.
using Tokens = std::vector<std::string>;

inline bool word(const std::string& t) { return std::isalpha(static_cast<unsigned char>(t[0])) || t[0] == '_'; }

/// One declaration at namespace scope: what comes before its body, its
/// initializer's braces or its semicolon.
struct Head {
    std::string scope;  // the namespaces around it
    Tokens tokens;
    [[nodiscard]] std::string key() const {
        std::string k = scope + "|";
        for (const std::string& t : tokens) k += t + " ";
        return k;
    }
};

/// A source read for its declarations: each head, and its directives.
struct Declared {
    std::vector<Head> heads;
    std::vector<std::string> includes, directives;  // as written, in order
};

inline Declared read_declarations(const std::string& clean) {
    Declared d;
    // The directives out of the way, with their continuations.
    std::string s;
    s.reserve(clean.size());
    bool more = false;
    for (std::string_view line : lines_of(clean)) {
        const std::size_t first = line.find_first_not_of(" \t");
        const bool directive = more || (first != std::string_view::npos && line[first] == '#');
        if (directive) {
            std::string text;
            for (char c : line)
                if (c != ' ' && c != '\t') text += c;
            (text.starts_with("#include") ? d.includes : d.directives).push_back(text);
            more = line.ends_with('\\');
        } else {
            s += line;
        }
        s += '\n';
    }
    struct Open {
        bool space;         // a namespace, export { or extern "C" {: what is in it is declared at its scope
        std::size_t scope;  // the scope's length before it
    };
    std::vector<Open> open;
    std::string scope;
    Head head;
    std::size_t inside = 0;    // braces open that hold no declarations of ours
    std::size_t round = 0;     // and parentheses, in the head
    bool goes_on = false;      // the head does after them: f(A a = {}), a constructor's a_{1}
    bool body_counts = false;  // an unscoped enum's: its names are the namespace's
    auto end_head = [&] {
        if (!head.tokens.empty()) {
            head.scope = scope;
            d.heads.push_back(std::move(head));
        }
        head = {};
        round = 0;
    };
    // At a `{`: is it a member's in a constructor's list, Foo() : a_{1}, b_{2} {?
    const auto in_member_list = [&] {
        const Tokens& h = head.tokens;
        if (h.empty() || !(word(h.back()) || h.back() == ">")) return false;
        for (std::size_t k = 1; k + 1 < h.size(); ++k)
            if (h[k] == ":" && h[k + 1] != ":" && (h[k - 1] == ")" || h[k - 1] == "noexcept")) return true;
        return false;
    };
    for (std::size_t i = 0; i < s.size();) {
        const char c = s[i];
        if (std::isspace(static_cast<unsigned char>(c))) {
            ++i;
            continue;
        }
        std::string t;
        if (c == 'R' && i + 1 < s.size() && s[i + 1] == '"') {
            const std::size_t o = s.find('(', i);
            const std::string close = o == std::string::npos ? "\"" : ")" + s.substr(i + 2, o - i - 2) + "\"";
            const std::size_t end = s.find(close, o == std::string::npos ? i + 2 : o);
            i = end == std::string::npos ? s.size() : end + close.size();
            t = "\"\"";
        } else if (is_word(c)) {
            const std::size_t from = i;
            while (i < s.size() && (is_word(s[i]) || (s[i] == '\'' && std::isdigit(static_cast<unsigned char>(s[from]))))) ++i;
            t = s.substr(from, i - from);
        } else if (c == '"' || c == '\'') {
            for (++i; i < s.size() && s[i] != c && s[i] != '\n'; ++i)
                if (s[i] == '\\') ++i;
            ++i;
            t = "\"\"";
        } else {
            t = std::string(1, c);
            ++i;
        }
        if (inside > 0) {
            if (t == "{") ++inside;
            else if (t == "}" && --inside == 0) {
                if (goes_on) {
                    goes_on = false;
                    continue;
                }
                if (body_counts) end_head();
                body_counts = false;
                continue;
            }
            if (body_counts) head.tokens.push_back(std::move(t));
            continue;
        }
        if (t == "{" && (round > 0 || in_member_list())) {
            inside = 1;
            goes_on = true;
            continue;
        }
        if (t == "{") {
            const Tokens& h = head.tokens;
            const std::size_t at = !h.empty() && h[0] == "export" ? 1 : 0;
            const bool is_namespace = h.size() > at && (h[at] == "namespace" || (h[at] == "inline" && h.size() > at + 1 && h[at + 1] == "namespace"));
            const bool group = (h.size() == 1 && h[0] == "export") || (h.size() == at + 2 && h[at] == "extern" && h[at + 1] == "\"\"");
            if (is_namespace || group) {
                open.push_back({true, scope.size()});
                if (is_namespace)
                    for (std::size_t k = at; k < h.size(); ++k) scope += h[k] + " ";
                head = {};
                round = 0;
                continue;
            }
            inside = 1;
            const bool is_enum = h.size() > at + 1 && h[at] == "enum" && h[at + 1] != "class" && h[at + 1] != "struct";
            if (is_enum) body_counts = true;
            else end_head();
            continue;
        }
        if (t == "}") {
            if (!open.empty()) {
                scope.resize(open.back().scope);
                open.pop_back();
            }
            head = {};
            continue;
        }
        if (t == ";") {
            end_head();
            continue;
        }
        if (t == "(") ++round;
        else if (t == ")" && round > 0) --round;
        head.tokens.push_back(std::move(t));
    }
    end_head();
    return d;
}

/// Words that say nothing about which declaration is meant.
inline bool common(const std::string& w) {
    static const std::set<std::string, std::less<>> words{
        "class", "struct", "enum", "union", "using", "const", "constexpr", "consteval", "constinit", "inline", "static", "thread_local",
        "noexcept", "return", "void", "bool", "int", "auto", "namespace", "export", "public", "private", "protected", "friend", "template",
        "typename", "operator", "override", "final", "explicit", "default", "delete", "nodiscard", "std", "string", "string_view", "size_t",
        "uint32_t", "uint8_t", "uint64_t", "int64_t", "float", "double", "true", "false", "nullptr", "unsigned", "char", "if", "else", "for",
        "while", "this", "decltype", "requires", "concept", "extern", "volatile", "mutable", "long", "short", "signed", "alignas", "sizeof"};
    return words.contains(w);
}

/// The index after the bracket that closes the one at `i`.
inline std::size_t past(const Tokens& t, std::size_t i) {
    const std::string open = t[i], close = open == "(" ? ")" : open == "[" ? "]" : open == "<" ? ">" : "}";
    std::size_t depth = 0;
    for (; i < t.size(); ++i) {
        if (open == "<" && t[i] == "(") {  // template<int N = (a > b)>
            i = past(t, i) - 1;
            continue;
        }
        if (t[i] == open) ++depth;
        else if (t[i] == close && --depth == 0) return i + 1;
    }
    return t.size();
}

/// A head without what does not name it: export, attributes, a template's
/// parameters, alignas(...).
inline Tokens bare(const Tokens& in, bool& is_template, bool& specialization) {
    Tokens out;
    for (std::size_t i = 0; i < in.size();) {
        const std::string& t = in[i];
        if (t == "export") ++i;
        else if (t == "[" && i + 1 < in.size() && in[i + 1] == "[") i = past(in, i);
        else if (t == "template" && i + 1 < in.size() && in[i + 1] == "<") {
            is_template = true;
            if (i + 2 < in.size() && in[i + 2] == ">") specialization = true;
            i = past(in, i + 1);
        } else if ((t == "alignas" || t == "decltype" || t == "__attribute__" || t == "explicit" || t == "__declspec") && i + 1 < in.size() &&
                   in[i + 1] == "(")
            i = past(in, i + 1);
        else {
            out.push_back(t);
            ++i;
        }
    }
    return out;
}

/// What a head declares: its names; `unknown` when they cannot be told.
struct Named {
    std::set<std::string> names;
    bool unknown = false;
    bool initialized = false;  // a variable the module's initializer may make
};

inline Named named(const Head& head) {
    Named r;
    bool is_template = false, specialization = false;
    const Tokens t = bare(head.tokens, is_template, specialization);
    if (t.empty()) return r;
    const std::string& first = t[0];
    if (first == "import" || first == "module" || first == "static_assert" || first == "asm") return r;
    const auto has = [&](std::string_view w) { return std::ranges::find(t, w) != t.end(); };
    const auto words_from = [&](std::size_t from) {
        for (std::size_t i = from; i < t.size(); ++i)
            if (word(t[i]) && !common(t[i]) && t[i].size() > 1) r.names.insert(t[i]);
        if (r.names.empty()) r.unknown = true;
    };
    const std::size_t paren = static_cast<std::size_t>(std::ranges::find(t, "(") - t.begin());
    const std::size_t equals = static_cast<std::size_t>(std::ranges::find(t, "=") - t.begin());
    if (has("operator")) {  // found by its operands' types
        words_from(paren < t.size() ? paren : 0);
        return r;
    }
    if (specialization) {  // found by what it is for
        words_from(0);
        return r;
    }
    if (first == "using" || first == "typedef") {
        if (t.size() > 1 && (t[1] == "namespace" || t[1] == "enum")) r.unknown = true;
        else if (first == "using" && equals < t.size() && equals > 0) r.names.insert(t[equals - 1]);
        else if (first == "using") {  // using a::b, c::d;
            for (std::size_t i = 1; i < t.size(); ++i)
                if (word(t[i]) && (i + 1 == t.size() || t[i + 1] == ",")) r.names.insert(t[i]);
        } else {
            for (const std::string& w : t)
                if (word(w) && !common(w)) r.names.insert(w);
        }
        r.unknown = r.unknown || r.names.empty();
        return r;
    }
    if (first == "namespace") {
        if (t.size() > 1) r.names.insert(t[1]);
        return r;
    }
    if (first == "class" || first == "struct" || first == "union" || first == "concept" || first == "enum" || first == "friend") {
        std::size_t i = 1;
        while (i < t.size() && (t[i] == "class" || t[i] == "struct" || t[i] == "union")) ++i;
        // Foo<Bar>: a partial specialization, found by its arguments too.
        if (std::ranges::find(t, "<") != t.end() && is_template && first != "concept") {
            words_from(i);
            if (i < t.size() && word(t[i])) r.names.insert(t[i]);
        } else if (first == "enum" && !(t.size() > 1 && (t[1] == "class" || t[1] == "struct"))) {
            for (const std::string& w : t)
                if (word(w) && !common(w)) r.names.insert(w);  // its enumerators with it
        } else if (i < t.size() && word(t[i])) r.names.insert(t[i]);
        else r.unknown = true;
        if (paren < t.size() && first != "concept") words_from(0);  // struct S f(...)
        return r;
    }
    if (has("requires") || first == "template" || (first == "extern" && t.size() > 1 && t[1] == "template")) {
        words_from(0);
        return r;
    }
    if (paren < t.size() && paren < equals) {
        const std::string& next = paren + 1 < t.size() ? t[paren + 1] : first;
        const bool value = std::isdigit(static_cast<unsigned char>(next[0])) || next == "\"\"" || next == "{" || next == "-" || next == "&";
        if (paren == 0 || !word(t[paren - 1])) {
            words_from(0);
            return r;
        }
        if (paren == 1) {  // NAME(...): a macro, or a deduction guide
            if (has("-") && has(">")) words_from(0);
            else r.unknown = true;
            return r;
        }
        r.names.insert(t[paren - 1]);
        r.initialized = value && !is_template && !has("inline") && !has("extern");
        return r;
    }
    // A variable, or several: `inline constexpr int a = 1, b[2]`.
    for (std::size_t i = 0; i < t.size(); ++i)
        if (word(t[i]) && !common(t[i]) && (i + 1 == t.size() || t[i + 1] == "=" || t[i + 1] == "," || t[i + 1] == "[")) r.names.insert(t[i]);
    if (r.names.empty()) r.unknown = true;
    r.initialized = !is_template && !has("inline") && !has("extern");
    return r;
}

/// A module a source imports, as it writes it (a.b, or :part), and whether
/// it passes it on.
struct Import {
    std::string module;
    bool exported = false;
    auto operator<=>(const Import&) const = default;
};
inline std::set<Import> imports_of(const Declared& d) {
    std::set<Import> out;
    for (const Head& h : d.heads) {
        const std::size_t at = h.tokens[0] == "export" ? 1 : 0;
        if (h.tokens.size() <= at + 1 || h.tokens[at] != "import") continue;
        Import i{{}, at == 1};
        for (std::size_t k = at + 1; k < h.tokens.size(); ++k) i.module += h.tokens[k];
        out.insert(std::move(i));
    }
    return out;
}

/// The module a source is a unit of: a.b, its partition left off.
inline std::string module_of(const Declared& d) {
    for (const Head& h : d.heads) {
        const std::size_t at = h.tokens[0] == "export" ? 1 : 0;
        if (h.tokens.size() <= at + 1 || h.tokens[at] != "module" || h.tokens[at + 1] == ":") continue;
        std::string name;
        for (std::size_t i = at + 1; i < h.tokens.size() && h.tokens[i] != ":"; ++i) name += h.tokens[i];
        return name;
    }
    return {};
}

/// The modules there are, in one state of their sources.
class Modules {
public:
    explicit Modules(const TextOf& text) : text_(text) {}

    /// What a module itself declares.
    struct Says {
        std::set<std::string> names;
        bool unknown = false;
        bool initialized = false;
        std::vector<Import> imports;  // by their full names
    };
    const Says& says(const std::string& module) {
        if (const auto it = known_.find(module); it != known_.end()) return it->second;
        Says& s = known_[module];
        // std's names are in files it includes: none can be told.
        const bool is_std = module == "std" || module.starts_with("std.");
        const std::string* text = is_std ? nullptr : text_(module);
        if (text == nullptr) {
            s.unknown = true;
            return s;
        }
        const Declared d = read_declarations(without_comments(*text));
        for (const Head& h : d.heads) {
            Named n = named(h);
            s.names.merge(n.names);
            s.unknown |= n.unknown;
            s.initialized |= n.initialized;
        }
        s.imports = full(d);
        return s;
    }

    /// A source's imports by their modules' full names.
    static std::vector<Import> full(const Declared& d) {
        std::vector<Import> out;
        const std::string own = module_of(d);
        for (const Import& i : imports_of(d)) out.push_back({i.module.starts_with(":") ? own + i.module : i.module, i.exported});
        return out;
    }

    /// Every module these imports reach: those passed on alone, or all.
    std::set<std::string> reach(const std::vector<Import>& from, bool exported_only) {
        std::set<std::string> out;
        std::vector<Import> next = from;
        while (!next.empty()) {
            const Import i = std::move(next.back());
            next.pop_back();
            if ((exported_only && !i.exported) || !out.insert(i.module).second) continue;
            const auto& more = says(i.module).imports;
            next.insert(next.end(), more.begin(), more.end());
        }
        return out;
    }

private:
    const TextOf& text_;
    std::map<std::string, Says> known_;
};

}  // namespace useddetail

/// What changed between two texts of one interface's source. `before` and
/// `after` find the other modules' sources as they were and are, for what
/// an import added or removed brings with it.
inline Change change_between(const std::string& was, const std::string& is, const TextOf& before, const TextOf& after) {
    using namespace useddetail;
    Change c;
    const std::string a = without_comments(was), b = without_comments(is);
    const auto la = lines_of(a), lb = lines_of(b);
    // Line for line, by number: a line added moves every line under it.
    for (std::size_t i = 0; i < la.size(); ++i) {
        if (i < lb.size() && la[i] == lb[i]) continue;
        const auto n = static_cast<std::uint32_t>(i + 1);
        if (!c.lines.empty() && c.lines.back().to + 1 == n) c.lines.back().to = n;
        else c.lines.push_back({n, n});
    }
    const Declared da = read_declarations(a), db = read_declarations(b);
    const auto all = [&](std::string why) {
        if (!c.everything) c.reason = std::move(why);
        c.everything = true;
    };
    if (da.directives != db.directives) all("its macros or conditions changed");
    c.whole_file = da.includes != db.includes;
    std::map<std::string, int> count;
    for (const Head& h : da.heads) ++count[h.key()];
    bool made_before = false, made_now = false;
    for (const Head& h : da.heads) made_before |= named(h).initialized;
    for (const Head& h : db.heads) {
        Named n = named(h);
        made_now |= n.initialized;
        if (--count[h.key()] >= 0) continue;
        if (n.unknown) all("a declaration it cannot name changed");
        c.names.merge(n.names);
    }
    // What an import added brings, and one removed takes away: what the
    // modules reached now and not before declare, and the other way.
    const auto ia = Modules::full(da), ib = Modules::full(db);
    if (ia != ib || made_before != made_now) {
        Modules mb(before), ma(after);
        for (const bool exported : {true, false}) {
            const auto was_there = mb.reach(ia, exported), is_there = ma.reach(ib, exported);
            const auto news = [&](const std::set<std::string>& these, const std::set<std::string>& not_these, Modules& m) {
                for (const std::string& module : these) {
                    if (not_these.contains(module)) continue;
                    const auto& s = m.says(module);
                    if (s.unknown) all("it imports " + module + " now, or no longer does");
                    c.names.insert(s.names.begin(), s.names.end());
                }
            };
            news(is_there, was_there, ma);
            news(was_there, is_there, mb);
            if (exported) continue;
            for (const std::string& m : was_there) made_before |= mb.says(m).initialized;
            for (const std::string& m : is_there) made_now |= ma.says(m).initialized;
        }
        if (made_before != made_now) all("whether it has variables to initialize changed");
    }
    return c;
}

/// The lines of a text (its comments left out) that say one of the names.
inline std::vector<std::uint32_t> lines_saying(const std::string& clean, const std::set<std::string>& names) {
    std::vector<std::uint32_t> out;
    std::uint32_t line = 1;
    std::string w;
    for (std::size_t i = 0; i < clean.size();) {
        if (clean[i] == '\n') {
            ++line;
            ++i;
        } else if (useddetail::is_word(clean[i])) {
            const std::size_t from = i;
            while (i < clean.size() && useddetail::is_word(clean[i])) ++i;
            w.assign(clean, from, i - from);
            if ((out.empty() || out.back() != line) && names.contains(w)) out.push_back(line);
        } else {
            ++i;
        }
    }
    return out;
}

inline bool touches(const std::vector<LineRange>& a, const std::vector<LineRange>& b) {
    for (const LineRange& x : a)
        for (const LineRange& y : b)
            if (x.from <= y.to && y.from <= x.to) return true;
    return false;
}

// --- The file beside an object that says what its compile used ---
//
//   sqmake used 1
//   <file>\t<from>-<to> <from>-<to>...

inline bool write_used(const std::string& path, const Used& used) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << "sqmake used 1\n";
    for (const auto& [file, ranges] : used) {
        out << file << '\t';
        for (const LineRange& r : ranges) out << r.from << '-' << r.to << ' ';
        out << '\n';
    }
    return static_cast<bool>(out.flush());
}

inline std::optional<Used> read_used(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    std::string line;
    if (!in || !std::getline(in, line) || line != "sqmake used 1") return std::nullopt;
    Used used;
    while (std::getline(in, line)) {
        const std::size_t tab = line.find('\t');
        if (tab == std::string::npos) return std::nullopt;
        std::vector<LineRange>& ranges = used[line.substr(0, tab)];
        const char* p = line.data() + tab + 1;
        const char* const end = line.data() + line.size();
        while (p < end) {
            LineRange r;
            const auto a = std::from_chars(p, end, r.from);
            if (a.ec != std::errc() || a.ptr == end || *a.ptr != '-') return std::nullopt;
            const auto b = std::from_chars(a.ptr + 1, end, r.to);
            if (b.ec != std::errc() || b.ptr == end || *b.ptr != ' ') return std::nullopt;
            ranges.push_back(r);
            p = b.ptr + 1;
        }
    }
    return used;
}

/// The folder commands run in, by every name clang may give it: its own, and
/// $PWD's when a link leads there (sqterm's home is reached through one).
inline std::vector<std::filesystem::path> names_of_here() {
    std::error_code ec;
    std::vector<std::filesystem::path> out{std::filesystem::current_path(ec)};
    if (const char* pwd = std::getenv("PWD"); pwd != nullptr && *pwd == '/' && std::filesystem::equivalent(pwd, ".", ec) && !ec)
        out.emplace_back(std::filesystem::path(pwd).lexically_normal());
    return out;
}

/// clang's own file (-dump-minimization-hints=) read: files under `here`,
/// by any of its names, by their path from it, as a build names them.
/// nullopt when it is not there, or is not what it should be.
inline std::optional<Used> read_hints(const std::string& path, const std::vector<std::filesystem::path>& here) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::nullopt;
    const std::string text((std::istreambuf_iterator<char>(in)), {});
    const auto json = sq::data::parse_json(text);
    if (!json) return std::nullopt;
    const auto* files = json.value.find("required_ranges");
    const auto* list = files ? files->array_if() : nullptr;
    if (list == nullptr) return std::nullopt;
    Used used;
    const auto line = [](const sq::data::JsonValue* at) -> std::optional<std::uint32_t> {
        const auto* l = at ? at->find("line") : nullptr;
        if (l == nullptr) return std::nullopt;
        if (const auto u = l->unsigned_integer_if()) return static_cast<std::uint32_t>(*u);
        if (const auto s = l->signed_integer_if(); s && *s >= 0) return static_cast<std::uint32_t>(*s);
        return std::nullopt;
    };
    for (const auto& f : *list) {
        const auto* name = f.find("file");
        const auto* ranges = f.find("range");
        const auto* said = name ? name->string_if() : nullptr;
        const auto* each = ranges ? ranges->array_if() : nullptr;
        if (said == nullptr || each == nullptr) return std::nullopt;
        std::filesystem::path p = std::filesystem::path(*said).lexically_normal();
        if (p.is_absolute())
            for (const auto& cwd : here)
                if (const auto rel = p.lexically_relative(cwd); !rel.empty() && *rel.begin() != "..") {
                    p = rel;
                    break;
                }
        std::vector<LineRange>& out = used[p.string()];
        for (const auto& r : *each) {
            const auto from = line(r.find("from")), to = line(r.find("to"));
            if (!from || !to) return std::nullopt;
            out.push_back({*from, *to});
        }
    }
    return used;
}

}  // namespace sqmake
