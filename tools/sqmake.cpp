// SPDX-License-Identifier: MIT
//
// sqmake: the squared SDK's build system (docs/spec.md).
//
//   sqmake [-C DIR] [-f FILE] [-j N] [--debug] [--explain] [--verbose]
//          [--check-kept] [GOAL...]
//                      build.lua (or FILE) in DIR read, and the goals (or
//                      its defaults) built: what is out of date, N at once
//                      (every core by default). A goal is a file, a verb
//                      (build, run, install, test: what each does is the
//                      build file's) or an action. --debug: the debug build
//                      (mode.debug; in build/debug unless .sqmake.lua says
//                      separate_debug = false). --explain prints each
//                      command that would run and why, what is left alone
//                      over a change and why, and runs nothing. --verbose:
//                      a line for each command, and a failed one's command.
//                      In a terminal the build is otherwise one line that is
//                      written over, warnings and errors in full above it;
//                      to a file or another program it is always the lines.
//                      --check-kept: after the build, what was left alone
//                      over a change compiled again and compared.
//   sqmake clean [-C DIR] [-f FILE] [--debug]
//                      every output build.lua names removed, and the state
//   sqmake reach [-C DIR] [-f FILE] [--debug] [--than FILE]
//                      each interface and how many files see it: "109
//                      src/a.cppm", the most first. --than FILE: those that
//                      reach many more than FILE, an earlier `reach`, says
//                      (GitHub's warnings in its Actions); never a failure
//   sqmake toolchain [FILE]
//                      the SDK's toolchain (FILE: squared/build/toolchain.lua)
//                      found here: each part, where and why, the fingerprint
//   sqmake call        one JSON request on stdin, one JSON response on
//                      stdout (squared's docs/developer/sdk-tools.md)
//   sqmake describe    what `call` can be asked, as JSON
//   sqmake --help | --version

#include <stdio.h>  // stdout, stderr: macros, not in the std module

import std;
import sqmake.cache;
import sqmake.files;
import sqmake.graph;
import sqmake.state;
import sqmake.progress;
import sqmake.reach;
import sqmake.run;
import sqmake.lua;
import sqmake.call;
import sqmake.toolchain;
import sq.data;

namespace {

constexpr std::string_view version = sqmake::tool_version;

int usage(std::FILE* out = stderr, int status = 2) {
    std::println(out, "usage: sqmake [-C DIR] [-f FILE] [-j N] [--debug] [--explain] [--verbose]\n"
                      "              [--check-kept] [GOAL...]\n"
                      "       sqmake clean [-C DIR] [-f FILE] [--debug]\n"
                      "GOAL: a file the build makes, a verb (build, run, install, test) or an action\n"
                      "       sqmake reach [-C DIR] [-f FILE] [--debug] [--than FILE]\n"
                      "       sqmake toolchain [FILE]\n"
                      "       sqmake std [--compile | --link] [FLAGS...]   import std for a hand build\n"
                      "       sqmake call < REQUEST.json\n"
                      "       sqmake describe\n"
                      "       sqmake --help | --version");
    return status;
}

int fail(std::string_view why) {
    std::println(stderr, "sqmake: {}", why);
    return 1;
}

}  // namespace

int main(int argc, char** argv) {
    const std::vector<std::string_view> args(argv + 1, argv + argc);
    if (!args.empty() && (args[0] == "--help" || args[0] == "-h" || args[0] == "help")) return usage(stdout, 0);
    if (!args.empty() && (args[0] == "--version" || args[0] == "version")) {
        std::println("sqmake {}", version);
        return 0;
    }
    if (!args.empty() && args[0] == "describe") {
        auto text = sq::data::write_json(sqmake::describe(), {.pretty = true, .newline_at_end = true});
        std::print("{}", text.text);
        return text ? 0 : 1;
    }
    if (!args.empty() && args[0] == "std") {
        // import std for a build by hand: the module and its object, made once
        // for $CXX and these flags (kept in the shared cache, std/), and the
        // arguments that use them printed for the compiler's command line:
        //   clang++ -std=c++23 $(sqmake std -std=c++23) hello.cpp -o hello
        bool compile = true, link = true;
        std::vector<std::string> flags;
        for (std::size_t i = 1; i < args.size(); ++i) {
            if (args[i] == "--compile") link = false;
            else if (args[i] == "--link") compile = false;
            else flags.emplace_back(args[i]);
        }
        std::vector<std::string> cxx;
        const char* env = std::getenv("CXX");
        const std::string words = env != nullptr && *env != '\0' ? env : "clang++";
        for (std::size_t i = 0; i < words.size();) {
            const std::size_t start = words.find_first_not_of(' ', i);
            if (start == std::string::npos) break;
            const std::size_t end = words.find(' ', start);
            cxx.push_back(words.substr(start, end - start));
            i = end == std::string::npos ? words.size() : end;
        }
        std::string dir = sqmake::cache_dir();
        dir = dir.empty() ? std::string("build/std") : dir + "/std";
        const auto m = sqmake::std_module(cxx, flags, sqmake::libcxx_std_cppm(cxx), dir);
        if (!m) return fail(m.error());
        if (m->built) std::println(stderr, "sqmake: std built for {}: {}", flags.empty() ? "no flags" : "these flags", m->pcm);
        std::string out;
        if (compile) out += "-fmodule-file=std=" + m->pcm;
        if (link) out += (out.empty() ? "" : " ") + m->obj;
        std::println("{}", out);
        return 0;
    }
    if (!args.empty() && args[0] == "toolchain") {
        const std::string file = args.size() > 1 ? std::string(args[1]) : "squared/build/toolchain.lua";
        auto description = sqmake::read_toolchain_description(file);
        if (!description) return fail(description.error());
        auto t = sqmake::resolve_toolchain(*description);
        if (!t) return fail("toolchain: " + t.error());
        std::println("  {:<12} {} (clang {}; from {})", "llvm", t->llvm_bin, t->clang_version, t->llvm_bin_from);
        std::println("  {:<12} {} (from {})", "sysroot", t->sysroot, t->sysroot_from);
        std::println("  {:<12} {} (libc++ {}; from {})", "runtimes", t->runtimes, t->libcxx_version, t->runtimes_from);
        std::println("  {:<12} {}", "std.cppm", t->std_cppm.empty() ? "(none: import std cannot be built)" : t->std_cppm);
        std::println("  {:<12} {}", "target", t->triple);
        std::println("  {:<12} {}", "fingerprint", t->fingerprint);
        return 0;
    }
    if (!args.empty() && args[0] == "call") {
        const std::string request((std::istreambuf_iterator<char>(std::cin)), {});
        int status = 0;
        std::print("{}", sqmake::call_text(request, status));
        return status;
    }
    std::string dir, file = "build.lua", than;
    std::size_t jobs = std::max(1U, std::thread::hardware_concurrency());
    bool explain = false, clean = false, debug = false, verbose = false, check_kept = false, reach = false;
    std::vector<std::string> goals;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string_view a = args[i];
        const bool has_value = i + 1 < args.size();
        if (a == "-C" && has_value) dir = args[++i];
        else if (a == "-f" && has_value) file = args[++i];
        else if (a == "-j" && has_value) {
            const std::string_view v = args[++i];
            if (std::from_chars(v.data(), v.data() + v.size(), jobs).ec != std::errc() || jobs == 0) return fail("-j: a number, 1 or more");
        } else if (a.starts_with("-j") && a.size() > 2) {
            if (std::from_chars(a.data() + 2, a.data() + a.size(), jobs).ec != std::errc() || jobs == 0) return fail("-j: a number, 1 or more");
        } else if (a == "--explain") explain = true;
        else if (a == "--debug") debug = true;
        else if (a == "--verbose") verbose = true;
        else if (a == "--check-kept") check_kept = true;
        else if (a == "clean" && goals.empty() && !clean) clean = true;
        else if (a == "reach" && goals.empty() && !clean) reach = true;
        else if (a == "--than" && has_value && reach) than = args[++i];
        else if (a.starts_with("-")) return usage();
        else goals.emplace_back(a);
    }
    std::error_code ec;
    if (!than.empty()) than = std::filesystem::absolute(than, ec).string();  // as it was typed: before -C
    if (!dir.empty()) {
        std::filesystem::current_path(dir, ec);
        if (ec) return fail("cannot enter " + dir);
    }
    auto ctx = sqmake::Context::create({.debug = debug});
    if (!ctx) return fail(ctx.error());
    if (auto loaded = (*ctx)->load(file); !loaded) return fail(loaded.error());
    sqmake::Graph& graph = (*ctx)->graph();
    const std::filesystem::path state_file = std::filesystem::path((*ctx)->build_dir()) / ".sqmake" / "state";

    if (reach) {
        const auto now = sqmake::reaches(graph);
        if (than.empty()) {
            std::print("{}", sqmake::reach_text(now));
            return 0;
        }
        std::ifstream in(than, std::ios::binary);
        if (!in) return fail("cannot read " + than);
        const std::string before((std::istreambuf_iterator<char>(in)), {});
        const auto more = sqmake::grew(sqmake::read_reach(before), now);
        // GitHub names a file from the repository's folder, not the build's.
        const char* repository = std::getenv("GITHUB_ACTIONS") != nullptr ? std::getenv("GITHUB_WORKSPACE") : nullptr;
        for (const auto& g : more) {
            if (repository != nullptr)
                std::print("::warning file={},title=An interface reaches further::",
                           std::filesystem::absolute(g.source, ec).lexically_normal().lexically_relative(repository).string());
            std::println("{} reaches {} files now, {} before: a change to it can compile them all again", g.source, g.is, g.was);
        }
        if (more.empty()) std::println("sqmake: no interface reaches many more files");
        return 0;
    }
    if (clean) {
        std::size_t removed = 0;
        for (const sqmake::Target& t : graph.targets()) {
            if (t.alias() || t.action) continue;  // an action's name is no file
            for (const std::string& o : t.outputs) removed += std::filesystem::remove(o, ec) ? 1 : 0;
            if (!t.depfile.empty()) std::filesystem::remove(t.depfile, ec);
            if (!t.used.empty()) std::filesystem::remove(t.used, ec);
        }
        std::filesystem::remove(state_file, ec);
        std::filesystem::remove_all(state_file.parent_path() / "seen", ec);
        std::println("sqmake: {} file(s) removed", removed);
        return 0;
    }
    if (goals.empty()) goals = (*ctx)->defaults();
    if (goals.empty()) return fail(file + " names no default (default(...)) and no goal was given");
    auto plan = graph.plan(goals);
    if (!plan) return fail(plan.error());
    sqmake::write_compile_commands(graph, (*ctx)->build_dir());
    const auto began = std::chrono::steady_clock::now();
    const bool one_line = !verbose && !explain && sqmake::Progress::can_be_one_line(stdout);
    sqmake::Files files;
    sqmake::State state = sqmake::State::load(state_file, files);
    sqmake::Runner runner(graph, state, files,
                          {.jobs = jobs, .explain = explain, .one_line = one_line, .extra_hash = (*ctx)->fingerprint(), .cache = sqmake::cache_dir()});
    auto result = runner.run(*plan);
    if (!result) return fail(result.error());
    if (result->failed) return 1;
    if (one_line && result->ran > 0) {
        // What the line came to: 12 built, 97 kept, 3 cached, 27 s.
        std::string said = std::format("sqmake: {} built", result->ran - result->cached);
        if (result->kept > 0) said += std::format(", {} kept", result->kept);
        if (result->cached > 0) said += std::format(", {} cached", result->cached);
        std::println("{}, {} s", said, std::chrono::round<std::chrono::seconds>(std::chrono::steady_clock::now() - began).count());
    } else {
        if (!explain && result->ran == 0) std::println("sqmake: up to date");
        if (result->kept > 0) std::println("sqmake: {} kept: what changed is nothing they use", result->kept);
        if (result->cached > 0) std::println("sqmake: {} of {} from the cache", result->cached, result->ran);
    }
    if (check_kept && !explain) {
        std::size_t checked = 0;
        const std::size_t wrong = runner.check_kept(*plan, checked);
        std::println("sqmake: {} kept compiled again: {}", checked, wrong == 0 ? std::string("all the same") : std::format("{} not the same", wrong));
        if (wrong > 0) return 1;
    }
    const std::uintmax_t limit = sqmake::cache_limit();
    if (const sqmake::Pruned gone = sqmake::prune_cache(sqmake::cache_dir(), limit); gone.entries > 0) {
        std::println("sqmake: the cache pruned: {} entries used longest ago removed", gone.entries);
        constexpr std::uintmax_t mb = 1024 * 1024;
        if (gone.wanted > 0 && limit > 0)
            std::println("sqmake: {} of them were used today: {} MB does not hold what is built here (it came to {} MB).\n"
                         "        SQMAKE_CACHE_SIZE={} in the environment would", gone.wanted, limit / mb, gone.held / mb,
                         std::bit_ceil(gone.held * 5 / 4 / mb));
    }
    return 0;
}
