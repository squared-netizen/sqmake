#!/usr/bin/env bash
# tools/vendor_squared_lua.sh SQUARED: copy squared's lua module (sq.lua: the
# Lua sandbox on a budget, and settings files), the Lua it carries
# (third_party/lua) and the error shape it uses (sq.errors) into
# third_party/squared-lua/, and record where from.
#
#   tools/vendor_squared_lua.sh ../squared/packages/package.squared-core/tree/squared
#
# Build files run in squared's one Lua sandbox, as sqedit's recipes do
# (squared's docs/plans/extensions.md, Sprint 5), so the environment and the
# budget are said once. The copy is committed, so a checkout builds offline,
# without squared beside it and from a compiler and a shell alone
# (tools/bootstrap.sh); run this again when squared's lua or errors module
# changes, then build, test and commit third_party/squared-lua/ with its PINNED.
set -euo pipefail
SRC=${1:?"squared's tree (the folder holding lua/)"}
[ -f "$SRC/lua/module.cppm" ] || { echo "no lua/module.cppm under $SRC" >&2; exit 1; }
[ -f "$SRC/errors/module.cppm" ] || { echo "no errors/module.cppm under $SRC" >&2; exit 1; }
[ -f "$SRC/third_party/lua/lua.h" ] || { echo "no third_party/lua/lua.h under $SRC" >&2; exit 1; }
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd -P)
OUT=$ROOT/third_party/squared-lua
mkdir -p "$OUT/src" "$OUT/lua" "$OUT/errors/src"
find "$OUT" -type f ! -name PINNED ! -name LICENSE -delete
cp "$SRC"/lua/*.cppm "$OUT/"
cp "$SRC"/lua/src/*.cpp "$OUT/src/"
cp "$SRC"/third_party/lua/* "$OUT/lua/"
cp "$SRC"/errors/*.cppm "$OUT/errors/"
cp "$SRC"/errors/src/*.cpp "$OUT/errors/src/"
commit=$(git -C "$SRC" rev-parse HEAD 2>/dev/null || echo unknown)
{
  echo "# squared's lua and errors modules (sq.lua, sq.errors) and its Lua,"
  echo "# copied by tools/vendor_squared_lua.sh."
  echo "# Do not edit: change them in squared, then copy them again."
  echo "from: squared $commit"
  echo "copied: $(date -u +%Y-%m-%d)"
  (cd "$OUT" && find . -type f ! -name PINNED ! -name LICENSE | LC_ALL=C sort | xargs sha256sum)
} > "$OUT/PINNED"
cp "$SRC/../../../../LICENSE" "$OUT/LICENSE" 2>/dev/null || true
echo "sq.lua and sq.errors copied into third_party/squared-lua ($commit)"
