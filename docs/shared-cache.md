# Using sqmake's shared build cache

sqmake has a local cache for compiled targets that produce compiler dependency
files, including the `std` module built for `import std`. The cache is enabled
by default and is shared by sqmake builds on the same machine. There is no
separate cache server or setup command: sqmake creates entries as builds
complete.

## 1. Choose where the cache lives

By default, sqmake uses the first applicable location:

1. `SQMAKE_CACHE`, if set to a non-empty value other than `off`.
2. `$PREFIX/var/cache/sqmake`, if `PREFIX` is set.
3. `~/.cache/sqmake`.

If all your builds run as the same user, the default is usually enough. To use
a custom location, set `SQMAKE_CACHE` in the environment used to launch sqmake:

```sh
export SQMAKE_CACHE="$HOME/.cache/sqmake-shared"
mkdir -p "$SQMAKE_CACHE"
```

For multiple users on one machine, choose a path they can all read and write,
for example `/var/cache/sqmake`. Have an administrator create it and grant
access to the intended users through an owner, group, or ACL. Do not make the
cache world-writable. Set the same `SQMAKE_CACHE` value in each user's shell
environment or build/CI service configuration.

The cache is intended to be shared by builds on the same machine; sqmake does
not promise cache compatibility across machines.

## 2. Run a normal sqmake build

Build a goal that uses `import std` as usual:

```sh
sqmake -j 4
```

The first build compiles `std` if there is no matching entry yet, then stores
the outputs and dependency information in the shared cache. Other eligible
compiled targets are cached as well. A later build can restore matching
outputs instead of compiling them again.

This is the normal build cache. Running `sqmake std` is a separate helper for
hand-written compiler invocations; it does not populate the normal build
cache's entry for the `std` target.

## 3. Keep builds cache-compatible

An entry can be reused only when the target's command and declared inputs match
and the files recorded in its compiler dependency file still have the same
contents. For `std`, that means the same compiler and flags, the same
`std.cppm`, and unchanged headers it read. Using `filesystem` in one project
and `iostream` in another does not by itself change the `std` target.

For reuse across workspaces, keep the build configuration consistent: use the
same sqmake build-directory name, toolchain, and relevant flags. The paths in
compiler commands are part of the command identity, so changing those can
prevent a cache hit.

## 4. Check that the cache is being used

Run the same build from another workspace with the same configuration. Cache
hits are marked `(cached)` in progress output; sqmake also reports the number
of targets restored from cache when the build finishes. A target that is
already up to date in that workspace may not need either a compile or a cache
restore.

If `std` is rebuilt, check that both builds see the same `SQMAKE_CACHE`, compiler
and flags, and that the toolchain's `std.cppm` and its included headers have
not changed. You can also use `sqmake --explain` to see why a target is being
rebuilt.

## 5. Set the cache size or disable it

The default size limit is 512 MB. Set `SQMAKE_CACHE_SIZE` to a number of
megabytes in the environment of every build using the cache:

```sh
export SQMAKE_CACHE_SIZE=2048
```

When the cache exceeds its limit, sqmake removes least-recently-used entries
until it is below four fifths of the limit. Evicted entries are rebuilt or
recreated on a later build as needed.

To disable the cache for a single invocation:

```sh
SQMAKE_CACHE=off sqmake
```

See [the specification's shared-cache section](spec.md#63-the-shared-cache)
for how entries are keyed and validated.
