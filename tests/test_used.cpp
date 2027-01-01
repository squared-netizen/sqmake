// SPDX-License-Identifier: MIT
// What changed between two texts of an interface (sqmake.used): the lines,
// the names it now declares, and what cannot be told.
#include <stdio.h>

import std;
import sqmake.used;

using namespace sqmake;

namespace {
int failures = 0;
void check(bool ok, std::string_view what) {
    if (!ok) {
        std::println(stderr, "FAIL {}", what);
        ++failures;
    }
}

const std::map<std::string, std::string> others{
    {"B", "export module B;\nexport import C;\nexport int b_makes();\n"},
    {"C", "export module C;\nexport struct Cee { int c; };\n"},
    {"S", "export module S;\nint counter = 1;\n"},
    {"A:part", "export module A:part;\nexport int of_part();\n"},
    {"M", "export module M;\nSQ_MAKES(things)\nexport int m();\n"},
};
Change between(std::string_view a, std::string_view b) {
    const TextOf find = [](const std::string& m) {
        const auto it = others.find(m);
        return it == others.end() ? nullptr : &it->second;
    };
    return change_between("export module A;\n" + std::string(a), "export module A;\n" + std::string(b), find, find);
}
/// A change that is the names said, and no more.
void names(std::string_view a, std::string_view b, std::set<std::string> want, std::string_view what) {
    const Change c = between(a, b);
    if (c.everything || c.names != want) {
        std::string got;
        for (const std::string& n : c.names) got += n + " ";
        std::println(stderr, "FAIL {}: {}{}{}", what, got, c.everything ? "everything: " : "", c.reason);
        ++failures;
    }
}
void everything(std::string_view a, std::string_view b, std::string_view what) { check(between(a, b).everything, what); }
}  // namespace

int main() {
    // Lines: by number, comments and trailing space no change.
    Change c = between("int a();\nint b();\nint c();\n", "int a();  // says more\nint b();\nint c();\n");
    check(c.lines.empty() && c.names.empty() && !c.everything, "a comment");
    c = between("int a();\nint b();\nint c();\n", "int a();\n\nint b();\nint c();\n");
    check(c.names.empty() && c.lines.size() == 1 && c.lines[0].from == 3, "a line added: every line from it");
    c = between("struct A { int x = 1; };\nint b();\n", "struct A { int x = 2; };\nint b();\n");
    check(c.names.empty() && c.lines == std::vector<LineRange>{{2, 2}}, "one line changed in a body");
    c = between("/* a\n b */ int a();\n", "/* x\n y */ int a();\n");
    check(c.lines.empty(), "a comment over lines");
    check(!between("inline const char* s() { return \"// one\"; }\n", "inline const char* s() { return \"// two\"; }\n").lines.empty(),
          "a string that looks like a comment");

    // Names: what namespace scope now declares.
    names("", "export int over(int a);", {"over"}, "a function");
    names("export int over(long a);", "export int over(long a);\nexport int over(int a);", {"over"}, "an overload");
    names("", "export inline int twice(int a = {3}, std::vector<int> b = {}) { return a * 2; }", {"twice"}, "braces in its parameters");
    names("", "inline Box::Box(int a) : size_{a}, next_(0) { grow(); }\nexport struct Far;", {"Box", "Far"}, "a constructor's members are no declarations");
    names("", "export template <typename T = int, int N = (3 > 2)> class Box { int hidden; };", {"Box"}, "a class template; not its members");
    names("", "export inline constexpr int limit = 7, other = 8;", {"limit", "other"}, "variables");
    names("", "export using Names = std::vector<int>;", {"Names"}, "an alias");
    names("", "export using far::away;", {"away"}, "a using declaration");
    names("", "export enum Color { red, green };", {"Color", "red", "green"}, "an enum: its enumerators are names here");
    names("export enum Color { red };", "export enum Color { red, blue };", {"Color", "red", "blue"}, "one of them added");
    names("", "export enum class Shade { dark };", {"Shade"}, "a scoped enum's are not");
    names("export struct One { int a; };", "export struct One { int a; int b; };", {}, "a member added is no name");
    names("", "namespace deep { export int inner(); }", {"inner"}, "in a namespace");
    names("namespace one { int f(); }", "namespace two { int f(); }", {"f"}, "the same in another namespace is another");
    names("", "export template <> struct Trait<Point> { static constexpr int v = 9; };", {"Trait", "Point"}, "a specialization: what it is for");
    names("", "export bool operator==(const Point& a, const Point& b);", {"Point"}, "an operator: its operands' types");
    names("", "export template <Small T> requires (sizeof(T) > 1) int pick(const T& v);", {"pick"}, "a constraint");
    names("", "[[nodiscard]] export alignas(16) int wide(int);", {"wide"}, "attributes are not its name");
    names("", "export const char* text() { return R\"x(int not_this();)x\"; }", {"text"}, "a raw string is not read");

    // Imports: what they bring, through what they pass on.
    names("", "export import B;", {"b_makes", "Cee"}, "an import added brings its modules' names");
    names("import B;\n", "import B;\nimport C;\n", {}, "one it reached already brings none");
    names("import B;\n", "export import B;\n", {"b_makes", "Cee"}, "now passed on: seen by more");
    names("import :part;\n", "", {"of_part"}, "one removed: what it took away");

    // What cannot be told.
    everything("#define SIZE 1\n", "#define SIZE 2\n", "a macro");
    everything("#if ONE\nint a();\n#endif\n", "#if TWO\nint a();\n#endif\n", "a condition");
    everything("", "SQ_MAKES(things)", "a declaration made by a macro");
    everything("", "export import M;", "an import of one");
    everything("", "export import Nowhere;", "an import of a module that is not there");
    everything("", "import std;", "std: its names are in files of its own");
    everything("", "int counter = start();", "a variable the module's initializer makes");
    everything("", "export import S;", "an import of a module that has one");
    check(!between("int counter = 1;", "int counter = 1;\nint other = 2;").everything, "one more where there was one already");
    c = between("#include <one.h>\nint a();\n", "#include <two.h>\nint a();\n");
    check(!c.everything && c.whole_file, "what it includes: every line of it");

    // The lines that say a name.
    check(lines_saying("a over b\nover_it\n\nx.over(1)\n", {"over"}) == std::vector<std::uint32_t>{1, 4}, "the lines that say a name, whole words");

    // The file beside an object.
    const auto file = (std::filesystem::temp_directory_path() / std::format("sqmake-used-{}", std::random_device{}())).string();
    const Used used{{"src/a b.cppm", {{1, 3}, {9, 9}}}, {"src/c.cppm", {{2, 2}}}};
    check(write_used(file, used) && read_used(file) == used, "what it used, written and read");
    std::ofstream(file) << "sqmake used 1\nsrc/a.cppm\t3-\n";
    check(!read_used(file), "not whole: not known");
    std::ofstream(file) << R"({"required_ranges":[{"file":"/w/src/a.cppm","range":[{"from":{"line":3,"column":1},"to":{"line":5,"column":2}}]},{"file":"/usr/x.h","range":[]}]})";
    const auto hints = read_hints(file, {"/v", "/w"});
    check(hints && hints->size() == 2 && hints->at("src/a.cppm") == std::vector<LineRange>{{3, 5}} && hints->contains("/usr/x.h"), "clang's file read");
    std::ofstream(file) << "{\"required_ranges\": [{\"file\": 3}]}";
    check(!read_hints(file, {"/w"}), "a file that is not clang's: not known");
    std::filesystem::remove(file);

    if (failures == 0) std::println("ok   used");
    return failures == 0 ? 0 : 1;
}
