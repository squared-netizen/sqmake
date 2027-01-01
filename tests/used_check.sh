#!/usr/bin/env bash
# tests/used_check.sh SQMAKE: the rule of what a file used (spec §5.5), by
# edits made to break it. Each is built from the same start: what the build
# left alone is compiled again and compared (--check-kept), so an object
# that should have been made again and was not fails here. Run in an empty
# folder, by run_check.sh. CXX: a clang that says what a compile used.
set -euo pipefail
export SQMAKE_CACHE=off
sqmake=$1
ok() { printf '  ok   %s\n' "$*"; }
die() { printf '  FAIL %s\n' "$*" >&2; exit 1; }

mkdir -p start/src
cat > start/src/far.cppm <<'C'
export module far;
export struct Far { int far = 5; };
export inline int far_of(const Far &f) { return f.far; }
C
cat > start/src/quiet.cppm <<'C'
export module quiet;
export inline constexpr int quiet_says = 4;
C
cat > start/src/rival.cppm <<'C'
export module rival;
export inline int over(int a) { return a + 100; }
C
cat > start/src/shapes.h <<'C'
#pragma once
#define SHAPES_SIDES 4
inline int sides() { return SHAPES_SIDES; }
C
cat > start/src/a.cppm <<'C'
module;
#include "shapes.h"
export module a;
export import far;
// one line of its own
export struct Inner { int x = 1; };
export struct Outer { Inner in; };
export struct Base { virtual ~Base() = default; virtual int f() { return 1; } };
export struct Derived : Base { int g() { return 2; } };
export template <typename T> struct Trait { static constexpr int v = 0; };
export template <typename T> int trait_of(const T &) { return Trait<T>::v; }
export inline int helper(int a) { return a + 1; }
export inline int outer_helper(int a) { return helper(a) * 2; }
export int over(long a);
export int dflt(int a, int b = 3);
export inline constexpr int limit = 7;
export constexpr int twice_limit() { return limit * 2; }
export enum class E { a, b, c };
export struct P { int q = 0; };
export template <typename T> concept Small = sizeof(T) <= 4;
export template <typename T> int pick(const T &) { return 1; }
export template <Small T> int pick(const T &) { return 2; }
export int four_sides() { return sides(); }
export struct Unused { int z; };
export inline int unused() { return 1; }
C
cat > start/src/a.cpp <<'C'
module a;
int over(long a) { return int(a); }
int dflt(int a, int b) { return a + b; }
C
# Uses nearly all of it.
cat > start/src/much.cpp <<'C'
import a;
int much() {
    Outer o; Derived d; Far q; P p;
    return o.in.x + d.f() + trait_of(p) + outer_helper(1) + over(1) + dflt(1) + twice_limit() + int(E::c) + far_of(q) + pick(p) + sizeof(Outer);
}
C
# Uses one thing, at the top; and nothing.
printf 'import a;\nint little() { Inner i; return i.x; }\n' > start/src/little.cpp
printf 'import a;\nint nothing() { return 0; }\n' > start/src/nothing.cpp
printf 'int much(); int little(); int nothing();\nint main() { return much() + little() + nothing() == 0; }\n' > start/src/main.cpp
cat > start/build.lua <<'L'
toolchain.cxxflags = {"-std=c++23", "-stdlib=libc++", "-O0", "-g"}
toolchain.ldflags = {"-stdlib=libc++"}
exe("app", map(glob("src/*.cpp*"), rules.module))
L
# Always built in the one folder, at/: an object says where it was compiled.
mv start at
(cd at && "$sqmake" --debug > ../first.txt 2>&1) || die "the first build: $(cat first.txt)"
(cd at && "$sqmake" --debug) | grep -q 'up to date' || die "a second build ran something"
ls at/build/debug/obj/src/much.cpp.o.used > /dev/null 2>&1 || die "no account of what much.cpp used"
cp -a at start
fresh() { rm -rf at && cp -a start at; }

# edit NAME FILE FROM TO KEPT: FROM becomes TO in FILE (python, so that
# neither is a pattern); the build, the check, and the files that may be
# left alone (of little, much, nothing), exactly those.
n=0
edit() {
    local dir=at
    n=$((n + 1))
    fresh
    python3 - "$dir/src/$2" "$3" "$4" <<'PY'
import sys
path, old, new = sys.argv[1:]
text = open(path).read()
assert old in text, old
open(path, "w").write(text.replace(old, new.replace("\\n", "\n"), 1))
PY
    (cd "$dir" && "$sqmake" --debug --explain > why.txt 2>&1 && "$sqmake" --debug --check-kept > out.txt 2>&1) || die "$1: $(cat "$dir/out.txt" "$dir/why.txt")"
    local kept=
    for f in little much nothing; do
        grep -q "^\[.*cxx src/$f.cpp" "$dir/out.txt" || kept+="$f "
    done
    [ "$kept" = "${5:+$5 }" ] || die "$1: left alone: ${kept:-none}, not ${5:-none}: $(cat "$dir/out.txt" "$dir/why.txt")"
    # --explain said the same, before.
    [ "$(grep -c '^kept: ' "$dir/why.txt" || true)" = "$(grep -o '^sqmake: [0-9]* kept:' "$dir/out.txt" | grep -o '[0-9]*' || echo 0)" ] ||
        die "$1: --explain: $(cat "$dir/why.txt")"
    (cd "$dir" && "$sqmake" --debug) | grep -q 'up to date' || die "$1: a second build ran something"
}
none="little much nothing"
edit "a comment" a.cppm "// one line of its own" "// and another" "$none"
edit "a member of what nothing uses" a.cppm "int z;" "int z, y;" "$none"
edit "a body nothing uses" a.cppm "unused() { return 1; }" "unused() { return 2; }" "$none"
edit "lines under all that is used" a.cppm "export struct Unused" "// more\n\nexport struct Unused" "$none"
edit "lines above it all" a.cppm "// one line of its own" "// one\n// two" "nothing"
edit "lines half way down" a.cppm "export int over(long a);" "\nexport int over(long a);" "little nothing"
edit "a field of a field" a.cppm "int x = 1;" "int pad = 0; int x = 1;" "nothing"
edit "a field's default" a.cppm "int x = 1;" "int x = 2;" "nothing"
edit "a virtual function of a base" a.cppm "virtual int f()" "virtual int e() { return 0; } virtual int f()" "little nothing"
edit "an inline body two calls down" a.cppm "return a + 1;" "return a + 5;" "little nothing"
edit "a better overload" a.cppm "export struct Unused" "export inline int over(int a) { return a + 2; } export struct Unused" "little nothing"
edit "a default argument" a.cppm "int b = 3" "int b = 4" "little nothing"
edit "a constant" a.cppm "limit = 7" "limit = 8" "little nothing"
edit "an enumerator" a.cppm "{ a, b, c }" "{ a, z, b, c }" "little nothing"
edit "a specialization" a.cppm "export struct Unused" "export template <> struct Trait<P> { static constexpr int v = 9; }; export struct Unused" "little nothing"
edit "a concept" a.cppm "sizeof(T) <= 4" "sizeof(T) <= 2" "little nothing"
edit "inline no more" a.cppm "export inline int helper(int a) { return a + 1; }" "export int helper(int a); int helper(int a) { return a + 1; }" "little nothing"
edit "an overload its callee finds" a.cppm "export inline int outer_helper" "export inline int helper(short a) { return a; } export inline int outer_helper" "little nothing"
edit "the better template gone" a.cppm "export template <Small T> int pick(const T &) { return 2; }" "" "little nothing"
edit "a macro" shapes.h "SIDES 4" "SIDES 3" ""
edit "a header's function" shapes.h "return SHAPES_SIDES;" "return SHAPES_SIDES + 1;" ""
edit "a variable to initialize" a.cppm "export struct Unused { int z; };" "int counter = helper(1); export struct Unused { int z; };" ""
edit "a module behind it" far.cppm "return f.far;" "return f.far + 1;" "little nothing"
edit "a module behind it, in nothing used" far.cppm "export struct Far" "export struct Farther; export struct Far" "little nothing"
edit "an import that brings a better overload" a.cppm "// one line of its own" "export import rival;" "little nothing"
edit "an import that brings names nothing says" a.cppm "// one line of its own" "export import quiet;" "$none"
ok "what each file used: $n edits; every file left alone compiles to what it was"

# Left alone once and changed again: compared with what it was built from.
fresh
cd at
sed -i 's/int x = 1;/int x = 6;/' src/a.cppm
"$sqmake" --debug > out.txt 2>&1 || die "a second change: $(cat out.txt)"
grep -q 'cxx src/little.cpp' out.txt && grep -q 'cxx src/much.cpp' out.txt && ! grep -q 'cxx src/nothing.cpp' out.txt || die "a second change: $(cat out.txt)"
# A build that stops half way: the next goes by what each was built from.
sed -i 's/int x = 6;/int x = 7;/' src/a.cppm
printf 'broken\n' >> src/main.cpp
"$sqmake" --debug -j1 > out.txt 2>&1 && die "a broken source built"
sed -i '/^broken$/d' src/main.cpp
sed -i 's/int z;/int z, y;/' src/a.cppm
"$sqmake" --debug --check-kept > out.txt 2>&1 || die "after a build that stopped: $(cat out.txt)"
rm -rf build/again && cp -r build/debug/obj build/again
"$sqmake" --debug clean > /dev/null && "$sqmake" --debug > out.txt 2>&1 || die "a clean build: $(cat out.txt)"
for o in little much nothing; do cmp -s "build/again/src/$o.cpp.o" "build/debug/obj/src/$o.cpp.o" || die "$o.cpp is not what a clean build makes"; done
cd ..
ok "changed twice, and over a build that stopped: what a clean build makes"

# The folder reached through a link, as sqterm's home is.
fresh && ln -s at linked
(cd linked && "$sqmake" --debug clean && "$sqmake" --debug && sed -i 's/int z;/int z, y;/' src/a.cppm && "$sqmake" --debug) > out.txt 2>&1
grep -q 'sqmake: 4 kept: ' out.txt || die "through a link: $(cat out.txt)"
ok "a folder reached through a link: the same"

# Sources outside the build file's folder, as squared's own build has them.
fresh && mkdir -p at/build_here && sed 's|src/|../src/|' at/build.lua > at/build_here/build.lua
(cd at/build_here && "$sqmake" --debug && sed -i 's/int z;/int z, y;/' ../src/a.cppm && "$sqmake" --debug) > out.txt 2>&1
grep -q 'sqmake: 4 kept: ' out.txt || die "sources outside: $(cat out.txt)"
ok "sources outside the build's folder: the same"

# An object that is not what its source makes: said, and made again.
fresh
(cd at && sed -i 's/int z;/int z, y;/' src/a.cppm && "$sqmake" --debug > /dev/null 2>&1 && printf 'x' >> build/debug/obj/src/nothing.cpp.o)
st=0; (cd at && "$sqmake" --debug --check-kept > out.txt 2>&1) || st=$?
[ "$st" = 1 ] && grep -q 'cxx src/nothing.cpp was left alone, and should not have been' at/out.txt || die "--check-kept: $(cat at/out.txt)"
(cd at && "$sqmake" --debug > out.txt 2>&1) && grep -q 'cxx src/nothing.cpp' at/out.txt || die "after --check-kept: $(cat at/out.txt)"
# A release build goes by what it imports: all of it.
fresh
(cd at && "$sqmake" > /dev/null 2>&1 && sed -i 's/int z;/int z, y;/' src/a.cppm && "$sqmake" > out.txt 2>&1)
[ "$(grep -c '^\[.*cxx src/' at/out.txt)" = 4 ] || die "a release build: $(cat at/out.txt)"
ok "--check-kept finds a wrong object and the next build makes it; a release build compiles all that import the change"
