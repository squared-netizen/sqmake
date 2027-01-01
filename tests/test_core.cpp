// SPDX-License-Identifier: MIT
// The graph (plan order, cycles, two makers), the command hash, the
// dependency-file reader, the state file and what it knows of files, the
// one-line progress.
#include <stdio.h>

import std;
import sqmake.files;
import sqmake.graph;
import sqmake.progress;
import sqmake.reach;
import sqmake.sha256;
import sqmake.state;

using namespace sqmake;

namespace {
int failures = 0;
void check(bool ok, std::string_view what) {
    if (!ok) {
        std::println(stderr, "FAIL {}", what);
        ++failures;
    }
}
Target t(std::string out, std::vector<std::string> ins, std::vector<std::string> argv = {"true"}) {
    return Target{{std::move(out)}, std::move(ins), Command{std::move(argv)}, {}, {}};
}
}  // namespace

int main() {
    Graph g;
    check(g.add(t("app", {"a.o", "b.o"})).has_value(), "add app");
    check(g.add(t("a.o", {"a.cpp"})).has_value(), "add a.o");
    check(g.add(t("b.o", {"b.cpp"})).has_value(), "add b.o");
    check(!g.add(t("a.o", {"other.cpp"})).has_value(), "a second maker of a.o refused");
    auto plan = g.plan({"app"});
    check(plan && plan->size() == 3 && g.at(plan->back()).outputs[0] == "app", "app planned last");
    check(!g.plan({"nothing"}).has_value(), "an unknown goal refused");

    Graph c;
    (void)c.add(t("x", {"y"}));
    (void)c.add(t("y", {"z"}));
    (void)c.add(t("z", {"x"}));
    auto cyc = c.plan({"x"});
    check(!cyc && cyc.error().find("a cycle") != std::string::npos, "a cycle refused, named");

    const Target one = t("o", {}, {"cc", "-c", "a"});
    check(command_hash(one) == command_hash(t("o", {}, {"cc", "-c", "a"})), "the same command, the same hash");
    check(command_hash(one) != command_hash(t("o", {}, {"cc", "-ca"})), "argument boundaries count");
    check(command_hash(one) != command_hash(one, "fingerprint"), "the fingerprint counts");

    const auto dir = std::filesystem::temp_directory_path() / std::format("sqmake-test-{}", std::random_device{}());
    std::filesystem::create_directories(dir);
    {
        std::ofstream d(dir / "a.d");
        d << "build/a.o: src/a.cpp include/a\\ b.h \\\n  include/c.h\n\ninclude/c.h:\n";
    }
    auto deps = read_depfile(dir / "a.d");
    check(deps && *deps == std::vector<std::string>{"src/a.cpp", "include/a b.h", "include/c.h"}, "a dependency file read");

    // What a file holds goes by its contents; its time and size only save
    // reading it again.
    const std::string one_file = (dir / "one.txt").string();
    std::ofstream(one_file) << "one";
    std::filesystem::last_write_time(one_file, std::filesystem::file_time_type::clock::now() - std::chrono::seconds(5));
    Files files;
    const auto fact = files.look(one_file);
    check(fact && fact->sure && fact->size == 3 && files.hex(one_file) == sha256_hex("one"), "a file's sum");
    std::ofstream(one_file) << "two";
    check(files.hex(one_file) == sha256_hex("one"), "looked at once a build");
    files.forget(one_file);
    const auto again = files.look(one_file);
    check(again && !again->sure && files.hex(one_file) == sha256_hex("two"), "forgotten, looked at again; just written, not sure");
    check(!files.look(dir.string()) && !files.look(one_file + ".none"), "a folder and a missing file hold nothing");

    State s = State::load(dir / "state", files);
    const VersionId a = s.version("src/a.cpp", 1), h = s.version("include/c.h", 2), m = s.version("src/m.cppm", 3), x = s.version("unused.h", 4);
    check(a == 0 && x == 3 && s.version("include/c.h", 2) == h && s.version("include/c.h", 5) == 4, "a number for each state of a file");
    const VersionId known = s.version(one_file, 6);
    std::filesystem::last_write_time(one_file, std::filesystem::file_time_type::clock::now() - std::chrono::seconds(5));
    files.forget(one_file);
    (void)files.look(one_file);
    s.set("build/a.o", Record{0x1234, {a, h, known}, {m}, true});
    check(s.save(files), "state saved");
    Files read_files;
    State back = State::load(dir / "state", read_files);
    const Record* r = back.find("build/a.o");
    check(r && r->hash == 0x1234 && r->kept && r->read.size() == 3 && r->imported.size() == 1, "state read back");
    bool same = r != nullptr;
    if (r)
        for (const VersionId v : r->read) same = same && (back.at(v) == s.at(a) || back.at(v) == s.at(h) || back.at(v) == s.at(known));
    check(same && back.at(r->imported[0]) == s.at(m), "its files' states with it");
    check(read_files.facts().size() == 1 && read_files.facts().contains(one_file), "and what the files held");
    std::ofstream(dir / "state", std::ios::app) << "v zz bad\n";
    Files none;
    check(!State::load(dir / "state", none).find("build/a.o"), "a state file that is not whole is no state");
    check(statedetail::numbers({1, 2, 3, 7, 9, 10}) == "1-3,7,9-10" && statedetail::read_numbers("1-3,7,9-10", 11)->size() == 6 &&
              !statedetail::read_numbers("3-1", 11) && !statedetail::read_numbers("11", 11),
          "numbers written as ranges");

    // What each interface reaches, and which reaches many more than it did.
    Graph mods;
    const auto unit = [&](std::string name, std::string module, std::vector<std::string> imports) {
        Target u{.outputs = {name + ".o"}, .inputs = {name}, .command = {{"true"}}};
        u.source = name, u.module = module;
        if (!module.empty()) u.bmi = module + ".pcm", u.outputs.push_back(u.bmi);
        for (const std::string& i : imports) u.inputs.push_back(i + ".pcm");
        check(mods.add(std::move(u)).has_value(), "a unit added");
    };
    unit("base.cppm", "base", {});
    unit("mid.cppm", "mid", {"base"});
    unit("a.cpp", "", {"mid"});
    unit("b.cpp", "", {"mid", "base"});
    const auto reached = reaches(mods);
    check(reach_text(reached) == "3 base.cppm\n2 mid.cppm\n", "each interface's reach, through what imports it");
    check(read_reach("3 base.cppm\n2 a b.cppm\n") == std::map<std::string, std::size_t>{{"base.cppm", 3}, {"a b.cppm", 2}}, "and read back");
    const auto more = grew({{"x", 10}, {"y", 100}, {"z", 10}, {"w", 200}}, {{"x", 29}, {"y", 130}, {"z", 300}, {"new", 500}, {"w", 230}});
    check(more.size() == 2 && more[0].source == "z" && more[1].source == "y", "many more: 20 files and a quarter; the most first");

    // One line, whatever the terminal's width.
    check(progress_line(12, 109, "cxx src/a.cpp", 60) == "[#-----------] 12/109 cxx src/a.cpp", "a line that fits");
    check(progress_line(12, 109, "cxx sq_app/src/ide/native_code.cpp", 46) == "[---------] 12/109 native_code.cpp",
          "a path that does not: the file");
    check(progress_line(12, 109, "module sq.term squared/term/module.cppm", 40).ends_with("12/109 sq.term"), "a module: its name");
    for (std::size_t columns = 1; columns < 90; ++columns)
        for (std::size_t done : {0UL, 7UL, 1000UL})
            check(progress_line(done, 1000, "cxx a/long/way/down/to_a_very_long_file_name_indeed.cpp", columns).size() <= columns, "never wider than the terminal");
    check(cut("h\u00e9llo", 2) == "h\u00e9", "cut by characters, not bytes");
    std::filesystem::remove_all(dir);

    if (failures == 0) std::println("ok   core");
    return failures == 0 ? 0 : 1;
}
