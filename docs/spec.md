# sqmake: draft specification

**Status: draft 0.2, 2026-11-20.** Phase 1 (§11) is built. What this
specification decides is marked as decided; what it only proposes is marked
as proposed, and the open questions are listed at the end. It grows from the
research note "sqpg Build System: Research and Recommendations" (2026-11-16)
and the SDK's plan for one C++23 toolchain (2026-11-19).

## 1. What sqmake is

sqmake is the squared SDK's build system. It builds what a project's
`build.lua` describes, and nothing else tells it what to build.

**It stands alone** (decided 2026-11-20). sqmake depends on no other tool of
the SDK: it reads no file, path or setting of sqpg's or square's, and runs
none of their commands. They may use it, through its command line or
`libsqmake`, as any program may; it never uses them. A project with a
`build.lua` builds with sqmake and nothing else, however it was made.

It keeps make's model (targets, prerequisites, a target rebuilt when what it
is made from changes) and drops make's syntax. It runs the build itself: it
never writes make, CMake or Ninja files for another tool to run.

### 1.1 Requirements (decided)

- **Small and self-contained.** One binary with a library behind it; no JVM,
  no Python, no daemon. It runs on the phone, in sqterm, as well as on a
  desktop or CI.
- **Offline.** A build makes no network request and downloads nothing.
- **Programmable.** Lua 5.4 describes builds; other programs use sqmake as a
  library (`libsqmake`).
- **Explainable.** `sqmake build --explain` prints the whole resolved graph
  and every command it would run. Nothing sqmake infers is hidden.
- **A strong reason for every concept make does not have.**

### 1.2 Where its ideas come from

| Idea | From | In sqmake |
| --- | --- | --- |
| The engine | Ninja | A graph run in-process, with command hashes and compiler-written header dependencies |
| The front door | Cargo | Conventions and a short declarative description: most projects need almost no build code |
| The escape hatch | Cargo's `build.rs`, Zig's `build.zig` | Real code, in Lua, for what conventions miss; no second language |
| Usage requirements | CMake | A library declares what its users need (include paths, flags, modules), and linking it applies them |

## 2. The model

### 2.1 Targets, rules and commands (decided)

A **target** is a file sqmake makes. It has **inputs** (files, and other
targets) and one **command** that makes it from them. A **rule** is a Lua
function that, given inputs and an output, returns a command. A **command**
is an argument list: a program and its arguments, run without a shell, so
there is no quoting and no shell syntax.

### 2.2 When a target is out of date (decided)

A target is rebuilt when any of these holds:

1. it does not exist;
2. its command's hash differs from the last time it was built;
3. an input, or a header its compile read (the compiler's dependency file,
   `-MMD -MF`, records which), does not hold what it held then;
4. what a module it imports was made from is not what it was: the module's
   source, a header that reads, its command, or the same of a module behind
   it. A debug build's source that makes no module is asked one thing more:
   whether it used any of what changed (§5.5);
5. the toolchain's fingerprint (§4.2) differs from the one it was built with.
   The fingerprint is part of every command's hash, so a new compiler or C++
   library rebuilds what it compiled even when the command line reads the
   same.

**Contents, not times** (0.15.0). A file saved again with the same text, or
touched by a pull, is not changed, and an object that comes out the same is
not archived or linked again. A file's sha256 is kept with its time and size
and taken again only when one of those differs. To make something again,
remove it.

A step that may do more than its outputs say (`target{}` with a stamp file) is
the exception: what is made from its outputs runs each time it does. `exact =
true` on a target says that its outputs are all it makes; sqmake's own rules
(compiles, archives, links, `apk{}`) are exact.

What sqmake learns between builds lives in the build folder's `.sqmake/`: one
small state file (each target's command hash, and the sums of what it was made
from), and the text of each module's source as it was last compiled against.
The state is written at most once a second while a build runs, and when it
ends.

## 3. Describing a build

### 3.1 A conventional project (decided 2026-11-21)

The conventions are Lua files in the workspace, not knowledge inside
sqmake (square's spec §4): a template's `sq/build/template.lua` knows its
layout, and a project's `build.lua` includes it. sqmake gives them the
building blocks (0.5.0):

```lua
-- sq/build/template.lua (a template's; generated)
local squared = include("squared/build/squared.lua")   -- squared's own libraries
local app = shlib{name = "mygame", srcs = glob("sq_app/src/*.cpp"), deps = squared}
apk{name = "mygame", manifest = "sq_android/AndroidManifest.xml", res = "sq_android/res",
    assets = "sq_android/assets", files = {{"lib/arm64-v8a/libmygame.so", app}}}

-- build.lua (the developer's)
include("sq/build/template.lua")
```

- `include(path)`: another Lua file, run in the build file's environment.
- `library{name, srcs, flags, public = {flags, link}, deps}`, `exe{...}`,
  `shlib{...}`: libraries with usage requirements (§3.3); a source is a
  module unit or not (scanned either way), or C.
- `target{..., cmds = {{...}, {...}}}`: commands in order, each run after
  the one before succeeded.
- `apk{...}`: apkpack's link (manifest, `res/`, `assets/`), add (the native
  library, `classes.dex`), sign and verify. The key is apkpack's
  (`~/.android/apkpack.pem`), made once with `apkpack keygen`: sqmake never
  makes one, so a squared key is never replaced.
- `write_file(path, text)` (0.6.0): a generated file written while the build
  file runs, and only when its content changes (so what reads it is not
  rebuilt for nothing); squared's asset index is one.
- `mode` (`mode.debug`, `mode.name`; `mode.sqmake` 0.14.1): the build's mode,
  `debug` or `release`, and which sqmake runs the build file, as
  `--version` says it (squared's version stamp writes it into an app).
- `read_file(path [, max_bytes])` (0.8.1): a file's text, at most
  max_bytes of it, or nil: state a build keeps for itself beside what it
  makes (squared's Console bridge: its port and secret, made once), or
  bytes from /dev/urandom.
- `toolchain.sdk()`'s table also says where the toolchain's parts are
  (`sysroot`, `runtimes`, `llvm_bin`, `target`), for what a build file names
  by path: Android's libraries in the sysroot, llvm-objcopy.

- `action{name, needs, cmd | cmds, desc, group}` (0.7.0; `group` 0.14.0): a named command,
  `sqmake install`, run each time a goal names it, once what it needs is
  built and nothing else is running, attached to the terminal (its stdin,
  its output as it comes: a log followed until interrupted works). Never a
  default, never up to date, no state; `clean` leaves its name alone. What
  an action does is the build file's: sqmake knows no devices, installers
  or platforms, so an Android template's `install` names its own tool, and
  another platform's names another. `group` (one word; "other" when not
  given) says where a tool lists the action, the same everywhere: sqIDE's
  Home has a card per group and its Commands sheet a heading per group,
  `sqmake call`'s plan gives it with each action, and an unknown goal's
  error lists the actions by group.

A generator's output (0.6.0): a source written as `{path, imports = {...}}`
is one a target makes, its imports given because it cannot be read while
the build file runs; `after = {...}` on `library{}`, `exe{}` or `shlib{}`
makes every compile wait for those files (the generator's headers).
template.android.cpp's sqgen step is the case.

Flags gathered from usage requirements are kept once each, at their first
place; archives at their last, so a link still finds each after its users.

There is no `project{...}` built into sqmake.

The C++ standard is not a project's choice: it is the toolchain's (§4.3).

### 3.2 The escape hatch (proposed syntax)

When a convention does not fit, the same file defines rules and targets:

```lua
local objs = map(glob "src/*.cpp", rules.cxx)
exe("mygame", objs)
```

Each of make's pain points has a plain replacement:

| make | sqmake |
| --- | --- |
| `$@`, `$<`, `$^` | named parameters: `out`, `ins` |
| pattern and implicit rules | an explicit map from sources to objects |
| `=`, `:=`, `?=` | one assignment, evaluated when it runs |
| tabs and shell quoting | commands as argument lists, no shell |
| `$(call ...)` and includes | ordinary functions, and `require` |

### 3.3 Usage requirements (decided)

A library declares, as public or private, the include paths, flags,
libraries and modules its users need. A target that links it gets the public
ones, and passes on those it re-exports. In 0.5.0: `library{}`'s `flags` are
its own, `public.flags` its users' too (and its own), `public.link` its
users' links'; its archive comes before its dependencies' on every link that
uses it, so a static link finds every symbol.

### 3.4 Verbs and the debug build (decided 2026-11-21, 0.8.0)

Every project answers the same few words, so a person, an editor or
sqgui never learns a project's own: `sqmake build`, `run`, `install`,
`test`, and sqmake's own `clean`. sqmake fixes what each means, not what
it does:

| verb | means |
|---|---|
| build | the product made (the build file's defaults), then its own step if it says one |
| install | the product put where it is used |
| run | the product started (installed first where that is how it runs) |
| test | the project's tests run |
| clean | what the build made removed (sqmake's own) |

What each does is said, in Lua, by whatever knows: a platform file
(squared's build/android.lua: install through the device, run through
the launcher), the template, or the build file; the last to say wins, so
a project overrides its platform with one line:

```lua
verb("install", {needs = {apk}, cmd = {device, "install", apk}})
verb("test", {needs = {tests}, call = function(m) return exec{"build/tests"} end})
```

`cmd` or `cmds` is the usual way; `call` is the escape hatch, a Lua
function run when the verb runs, given `mode`, with `exec()` for commands
(only there: a build file never runs a command while it is read), its
status the verb's. A verb nothing says is an error naming the verb. A
project's own words (Android's `logcat`, `devices`) stay `action{}`,
which may not take a verb's name. sqmake knows no platform.

`--debug`, on any verb, is the debug build: `mode = {debug, name}` for
the build file, which says what that is (squared's template: the
Console, DEV_LOG, a debuggable APK). It builds in `build/debug`, so
switching never rebuilds the other; a project opts out in `.sqmake.lua`
beside the build file (values only): `separate_debug = false`.

## 4. Toolchains

### 4.1 One toolchain, defined once (decided)

A toolchain is explicit: sqmake never detects compilers. The SDK has one, for
every C++ module it builds: **clang 23, libc++ 23 and bionic**, from sqterm's
own `llvm`, `runtimes` and `sysroot` packages on the phone, and from
apt.llvm.org's clang 23 with the same `sysroot` and `runtimes` on CI. It is
described once, in squared, as data: `build/toolchain.lua` (values only:
the clang version, the API level, the target, the flags, and where each part
is). sqmake reads it and finds each part itself (changed 2026-11-21: from
`toolchain.sh`, run with bash): no shell, no wrapper scripts, and each part
checked by looking (`std::filesystem`, permission bits) rather than by
libc's `access()`, which bionic answers wrongly for bash's `[ -x ]`. A part
not found is named, with where it was looked for and how to get it (`no
clang and clang++ at ... (set SQ_LLVM_BIN; in sqterm: pkg install llvm)`);
`sqmake toolchain` prints what it found and why. make's build reads
`toolchain.sh`, the same toolchain in bash, until make goes (phase 4);
squared's `tools/check_toolchain.sh` holds the two to the same flags and
fingerprint.

The Android NDK serves only while the SDK moves to that toolchain (the plan
"One C++23 toolchain"): until the `sysroot` package carries Android's own
API headers and stub libraries.

### 4.2 The fingerprint (decided)

Every toolchain has a **fingerprint**: a short hash of the compiler's
version, the C++ library's version, the target triple and API level, and
every flag that changes a compiled module (§4.3). The SDK's is
`toolchain.sh`'s, byte for byte (the first 16 hex digits of the SHA-256 of
five lines: clang's version line, `libc++ <version>`, the flags on every
compile, the C++ flags, the link flags), so make's build and sqmake's name
the same BMI folders. It names the folder that
holds compiled modules (§5.2), and it is part of every command's hash (§2.2).

### 4.3 Flags that change a compiled module (decided)

These belong to the toolchain, never to a target, and go on every compile and
link alike: the C++ standard (`-std=c++23`), the C++ library
(`-stdlib=libc++`), the runtime and unwind libraries (`-rtlib=compiler-rt`,
`-unwindlib=libunwind`), threads (`-pthread`), bionic's ctype macro
(`-D__BIONIC_CTYPE_INLINE=inline`) and the optimisation level. A target that
asks for another value is refused with a plain message naming the flag,
before clang's "module file was compiled with ..." can happen.

`-rtlib=compiler-rt` looks like a link flag, but it turns on target features
(outline atomics, function multiversioning): given at the link alone, it made
CI's clang refuse its own std module (sqterm #21, 2026-11-19).

## 5. C++ modules

### 5.1 Order (decided)

Before it compiles, sqmake reads each source's module declarations itself
(`export module`, `module`, `import`, `export import`, partitions; comments
and strings skipped) and orders the compiles by them: a module's interface is
compiled before what imports it, its BMI an input of each importer.

Not clang-scan-deps (changed 2026-11-20, from draft 0.1): it runs the
compiler inside itself, but the SDK's compilers were toolchain.sh's
wrappers, whose sysroot, headers and target flags it would not see, so scanning
squared failed on its headers. The declarations alone need no toolchain and
are quick on the phone. The limit: a module or import declaration made by a
macro, or under `#if`, is not seen; squared writes neither. A header unit
(`import <x>;`) is refused. Imports written in a header the source includes
with quotes (`#include "x.h"`, found beside the file that includes it, and
the headers it includes) are the source's too (0.6.0): squared's headers
import its modules.

### 5.2 Compiled modules (decided)

A compiled module (a BMI, `.pcm`) is an output in the graph, like an object
file, kept in `build/modules/<fingerprint>/`. A BMI made by another compiler
or with other flags is never found there, rather than found and refused.

### 5.3 The standard library module (decided)

`import std` is one node per fingerprint: built once from the C++ library's
own `std.cppm` (the `runtimes` package's) and shared by every target that
imports it.

### 5.3a `import std` in a hand build (decided 2026-11-22, 0.10.0)

Small programs built by hand, one `clang++` line, should not need a
precompile step written out each time. `sqmake std [FLAGS...]` builds libc++'s
`std` module and its object for `$CXX` and those flags, once, keeps them in
the shared cache (`std/<key>/`, the key the compiler's version, its words,
the flags and `std.cppm`'s path and time), and prints what the compile and
the link need:

```sh
clang++ -std=c++23 $(sqmake std -std=c++23) hello.cpp -o hello
clang++ -std=c++23 $(sqmake std --compile -std=c++23) -c a.cpp      # the module only
clang++ a.o $(sqmake std --link -std=c++23) -o a                      # the object only
```

Nothing precompiled is shipped in a package: a compiled module is valid only
for the compiler and flags that made it, so it is made where it is used.
`std.cppm` is found as the build finds it, from the compiler's own module
manifest. Built beside its place and renamed in, so two at once leave one
whole pair.

### 5.4 Libraries written as modules (decided)

A library written as modules (sqcart, sqdrive) is vendored as sources and
built by its consumer's toolchain. A compiled module never travels between
repositories or machines.

### 5.5 What each file used (decided 2027-01-01, 0.15.0)

A source that imports a module can see all of it and everything it passes on,
and most use little of it: of 109 files a repair in squared compiled, 104 came
out as they were. So a debug build asks clang what each compile used
(`-dump-minimization-hints`: the lines of each module's source whose
declarations it read), and when an interface changes, a source that makes no
module itself is compiled again only when one of these holds:

- a line it used is not what it was **at the same line number**. Lines added
  above what it used move it, and the debugger would show the wrong ones, so
  that is a change too (Jesse, 2027-01-01);
- a name that the module did not declare before, or declared otherwise, or that
  an import now brings, is said in its own text, in a header's of its own or in
  the lines it used: an overload, a specialization or a better match may be
  found now. An operator is known by its operands' types;
- the change is one this does not follow: a macro or a condition, a declaration
  made by a macro, a header an interface includes, how a module is compiled,
  whether a module has variables to initialize, `import std` added, or what it
  used is not known.

Comments and the space at the end of a line are no change. Interfaces are
always compiled again: what they pass on is not theirs to judge, and they are
cheap. A release build's sources are compiled again for every change, and so
are all with a clang before 23.

What was left alone is **kept**: `sqmake: 57 kept`. `--explain` says of each
compile why it runs, by file and line, and of each kept file what changed.
`--check-kept` compiles everything kept since its last compile again, beside
its object, and compares: an object that is not the same is named, made again
by the next build, and the command fails. sqmake's tests do so over a list of
edits made to break the rule (`tests/used_check.sh`).

The research, and what the rule did on 26 real changes:
`docs/design/research/rebuild-size.md` in squared's repository.

### 5.6 What each interface reaches (decided 2027-01-01, 0.15.0)

`sqmake reach` prints each interface's source and how many files see it, the
most first: `109 squared/term/piped_process.cppm`. `sqmake reach --than FILE`,
FILE being an earlier `reach`, prints the interfaces that reach many more files
than they did: 20 more, and a quarter more. In GitHub's Actions each is a
warning on the file. It never fails a check (Jesse, 2027-01-01: "Warn").

## 6. Running a build

### 6.1 Stages (decided)

1. **Load:** Lua evaluates the build file; it registers toolchains, rules
   and targets through sqmake's API.
2. **Resolve:** conventions fill in sources and outputs; usage requirements
   flow along dependency edges.
3. **Plan:** a directed acyclic graph of files and commands, module
   dependencies included (§5.1); a cycle is refused.
4. **Check:** each node is marked out of date or not (§2.2).
5. **Run:** out-of-date nodes whose inputs are ready run on a thread pool;
   progress is reported as they finish.

**What a build says** (0.15.0). In a terminal: one line, written over as the
build goes, and never wider than the terminal, which is asked each time (a
phone turns). What the commands say, warnings and errors, is printed whole
above it, and the build ends with what it came to:

```text
[####------] 12/52 native_code.cpp
sqmake: 52 built, 57 kept, 27 s
```

The count is of what this build has to run; it settles as targets are found to
be as they should. `--verbose`, and any output that is not a terminal (a file,
a pipe, `sqmake call`, sqIDE's Home): a line for each command, `[3/109] cxx
src/a.cpp`, and a failed command's whole command line, as before 0.15.0.

### 6.2 What it is built from (decided)

C++23 modules, `import std`. The standard library does the work it can:
`std::filesystem` for paths and times, `std::jthread` and a queue for
parallelism, `std::ranges` and `std::span` for the graph, `std::expected` for
each step's result, `std::print` for output. Custom code is the graph, the
dependency-file reader and the hash, and each is justified in the developer
documentation.

Design patterns: **Command** (each step: hashable, loggable, printable by
`--explain`), **Strategy** (toolchains), **Observer** (progress and logs,
apart from the scheduler), **Builder** (Lua's registration of targets and
rules), **Factory** (`Context::create`).

### 6.3 The shared cache (decided 2026-11-22, 0.9.0)

Compiles are shared between builds on one device. A target that writes a
dependency file says exactly what it read, so its outputs are kept in a
cache under a key of its command (which carries the toolchain's
fingerprint) and its inputs' contents, with the list of what it read and
each file's sha256. A build anywhere on the device running the same
command over the same inputs, whose headers still hash the same, takes
the outputs from there: `[n/N] cxx ... (cached)`, and at the end `M of N
from the cache`. A header changed is compiled again; changed back, it is
the cache's once more.

So the commands must be the same in every workspace: they name the build
folder as the build file does (relative; every command runs in the build
file's folder), the toolchain's resource directory included. A framework
installed once (squared's, `$PREFIX/share/squared/VERSION`) is then
compiled once a device: sqterm's APK in a second workspace took 423 of
449 steps from the cache (2 s, against 19 s), its library byte for byte
the first's.

The cache is `$SQMAKE_CACHE`, else `$PREFIX/var/cache/sqmake` (sqterm's),
else `~/.cache/sqmake`; `SQMAKE_CACHE=off` is none. Entries are written
whole, beside, then renamed into place, so builds at once never see half
of one. It is kept under `$SQMAKE_CACHE_SIZE` megabytes (512 unless said;
one APK's worth is about 70 MB): after a build over it, the entries used
longest ago go until it is under four fifths of it (0.9.1). When any of those
was used in the last day, the build says that the limit does not hold what is
built here, and one that would (0.15.0): a debug build of sqIDE is 149 MB.

For setup instructions, see [Using sqmake's shared build cache](shared-cache.md).

### 6.4 The compile database (decided 2026-11-25, 0.13.0)

Every build writes `<build>/compile_commands.json`: each compile the
build file describes (a C or C++ source, a module unit, std), with its
folder, its source, its whole command and its object, as clang's tools
read it (clang-tidy, clangd). It is written before anything runs, so the
sources a failed build did not reach are in it, and only when it changes.
A module unit's command names the folder of the BMIs it imports: a tool
reading it needs the build to have made them (squared's lint builds
first).

### 6.5 Where an object goes (decided 2026-11-26, 0.13.1)

`rules.cxx`, `rules.cc` and `rules.module` put a source's object at
`<build>/obj/` and the source's own path, with what would leave that
folder renamed: a `..` part is `__`, a leading `/` is `_/`
(`../lib/a.cpp` makes `obj/__/lib/a.cpp.o`, `/src/b.cpp` makes
`obj/_/src/b.cpp.o`). Before 0.13.1 the path was appended as it was, so a
source three folders up (a package beside the project, say) had its
object written outside the build folder, beside the build file.

### 6.6 The archiver (decided 2026-11-27, 0.13.2)

A library is archived by `toolchain.ar` when the build file or
`toolchain.sdk` names one; otherwise by `$AR` (in words, as `$CXX`), else
the first of `ar` and `llvm-ar` found on `$PATH`, else `ar`. sqterm's llvm
package has `llvm-ar` and no `ar`, so a build file that sets no toolchain
(squared-pg's, sqcart's) failed there with status 127 before 0.13.2.

## 7. The library and the command line

### 7.1 Packaging (decided)

- **`libsqmake`**: the graph, the executor and the Lua bindings. It knows
  nothing of the programs that use it (§1).
- **`sqmake`**: a thin command line over the library. A feature the command
  line needs and the library lacks is a gap in the library.
- **Interface:** C++23 modules. A small C interface over them can come later,
  if a tool in another language needs one.
- **Its own program:** sqmake is installed, versioned and released on its
  own (in sqterm: `pkg install sqmake`), never folded into another tool's
  binary.

### 7.2 Lua state (decided; one sandbox since 0.13.3)

sqmake works alone and embedded; the host decides who owns the Lua state:

```cpp
auto ctx = sqmake::Context::create({});              // sqmake makes its own state
auto ctx = sqmake::Context::create({.lua = {L}});    // the host passes one
```

- **Alone** (the command line): sqmake makes a state and closes it when the
  context goes.
- **Embedded** (any program with a Lua 5.4 state of its own: an editor, an
  IDE, another of the SDK's tools): sqmake uses the host's state, never
  closes it, and puts its API in its own `sqmake` table. The host gets no
  hook into sqmake beyond that API.
- **Version:** `create()` refuses anything but Lua 5.4, as a
  `std::expected` error.
- **Sandbox:** a build file runs in squared's one Lua sandbox (sq.lua,
  vendored in `third_party/squared-lua`): its own environment table with
  Lua's safe libraries, the base functions that reach nothing outside,
  `os.getenv`, `print` (to where `exec` writes) and sqmake's API; it reaches
  the host's globals only where the host allows it.
- **Budget:** alone, the state has sq.lua's budget, 64 MiB of heap and 100
  million steps, so a build file that never ends stops with its line instead
  of hanging the Runner (squared's own build uses about 348 KB and 209
  thousand steps). Embedded, the allocator and hook are the host's, and so is
  the budget.
- **Settings files** (`build/toolchain.lua`) are read by sq.lua's
  `read_settings`: an empty environment, nothing to call, values only.

## 8. Not sqmake's

- **Code with its own build** (a library built with CMake, say) is a prebuilt
  artifact or one opaque step, never reimplemented.
- **Making projects**: workspaces, templates and kits are other tools'
  (sqpg, square). What they make, sqmake builds through its `build.lua`,
  like any project's.

## 9. Risks

- **Growing into CMake.** Every concept needs a strong reason (§1.1).
- **Inference hiding behaviour.** `--explain` always shows the resolved graph.
- **Dependency files.** Incremental builds rely on reading clang's (and
  GCC's) dependency files exactly.
- **Full Lua permits unreadable build files.** Whether to narrow the API, as
  Meson narrows its language, is open.

## 10. Decisions (2026-11-20)

The questions draft 0.1 left open, decided as recommended, and one more:

- [x] **sqmake is independent of sqpg** (and of square): it never reads or
  runs them, and needs neither to build; §1.

- [x] **sqmake builds the whole workspace**, squared and the kits included:
  modules are built by their consumer's toolchain (§5.4), so a workspace's
  build is one graph.
- [x] **The template gives the layout; `build.lua` declares** the name, the
  kind and what it depends on (§3.1).
- [x] **Make stays** until sqmake builds and installs sqterm on the phone.
- [x] **The Lua API is 0.x**: no stability promised to other tools yet.
- [x] **The build file is `build.lua`.**

## 11. Phases

1. **The engine** (sqmake 0.1.0, done): targets, the plan, commands as argument
   lists, command hashes and dependency files in a state file, a parallel
   runner, `--explain`, `clean`, build files in Lua 5.4, alone or embedded.
2. **Toolchains and modules** (sqmake 0.2.0, done): `toolchain.sdk()` reads
   `build/toolchain.sh` (its wrappers, fingerprint, std.cppm), and from
   0.4.0 `build/toolchain.lua`, found with no shell (§4.1); the
   fingerprint is in every command's hash and names the BMI folder; module
   declarations order the compiles; one std module. And `sqmake call` and
   `describe` (0.3.0, done): the SDK's tool protocol (squared's
   docs/developer/sdk-tools.md), JSON through sq.data (vendored).
3. **Conventions**: squared, the app and the APK (apkpack) built from Lua
   files in the workspace. The building blocks (0.5.0, done: §3.1):
   `include()`, `library{}`/`exe{}`/`shlib{}` with usage requirements, a
   target of several commands, `apk{}`. Then (0.6.0, done): `write_file`,
   headers' imports, flags kept once; squared's `build/squared.lua` (its
   libraries) and template.android.cpp's `sq/build/template.lua` build
   sqterm's APK with no make and no shell.
4. **The switch**: sqterm built and installed with sqmake, on the phone.
   sqmake itself (2026-11-25): its `build.lua`, and `tools/bootstrap.sh`,
   which makes the first sqmake with a compiler and a shell; no Makefile.
