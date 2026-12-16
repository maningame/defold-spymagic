#!/usr/bin/env bash
# Host tests, no engine and no network: the core alone (test/host/core_test.cpp), then the whole extension as
# a Lua module for Lua 5.1 and LuaJIT with the engine and the network replaced by mocks (test/host_sdk.h,
# test/host/spymagic_host.cpp) running test/cases.lua, then both under ASan and UBSan. The stand-in is Defold 1.14.2;
# one more build with SPYMAGIC_HOST_LEGACY runs the cases on the declaration and events of 1.14.1.
#
#   test/host.sh
#
# Needs g++, curl, git, lua5.1 with headers (liblua5.1-0-dev). The JSON encoder stands in for the engine's:
# lua_cjson.c of Defold 1.14.1 (CJSON_FROM), fetched into $WORK. Defold 1.14.2 replaced lua-cjson with its own
# encoder on the SIMD lexer of dlib, too tied to the engine to build here; it refuses the same values (NaN,
# infinity, excessively sparse arrays, nesting over 1000), and test/e2e.sh runs the real one. LuaJIT comes from
# LUAJIT_DIR (built src/luajit and headers) or is built in $WORK. Temporary files go to WORK
# (/var/tmp/spymagic-test by default).

set -e

cd "$(dirname "$0")/.."

WORK=${WORK:-/var/tmp/spymagic-test}
CJSON_FROM=${CJSON_FROM:-1.14.1}
mkdir -p "$WORK"

CJSON=$WORK/cjson-$CJSON_FROM
if [ ! -f "$CJSON/lua_cjson.c" ]; then
  mkdir -p "$CJSON"
  base=https://raw.githubusercontent.com/defold/defold/$CJSON_FROM/engine/script/src/luacjson
  for file in lua_cjson.c strbuf.c strbuf.h fpconv.c fpconv.h; do
    curl -sSfL -o "$CJSON/$file" "$base/$file"
  done
fi

if [ -z "$LUAJIT_DIR" ]; then
  LUAJIT_DIR=$WORK/luajit
  if [ ! -x "$LUAJIT_DIR/src/luajit" ]; then
    rm -rf "$LUAJIT_DIR"
    git clone -q --depth 1 -b v2.1 https://github.com/LuaJIT/LuaJIT.git "$LUAJIT_DIR"
    make -C "$LUAJIT_DIR" -j8 > /dev/null
  fi
fi
LUAJIT=$LUAJIT_DIR/src/luajit

FLAGS="-std=c++11 -Wall -Wextra -Werror -fno-exceptions -fno-rtti"
SANITIZE="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all"

echo "== core"
g++ $FLAGS -O2 spymagic/src/core.cpp test/host/core_test.cpp -o "$WORK/core_test"
"$WORK/core_test"
g++ $FLAGS $SANITIZE spymagic/src/core.cpp test/host/core_test.cpp -o "$WORK/core_test_asan"
"$WORK/core_test_asan" | sed 's/^core:/core, ASan + UBSan:/'

build() { # build <dir> <Lua headers> [flags]: spymagic_host.so for that Lua
  local dir=$WORK/$1 headers=$2
  shift 2
  mkdir -p "$dir/include"
  ln -sfn "$headers" "$dir/include/lua"
  gcc -O2 -fPIC "$@" -w -I "$dir/include" -c "$CJSON/lua_cjson.c" -o "$dir/lua_cjson.o"
  gcc -O2 -fPIC "$@" -w -c "$CJSON/strbuf.c" -o "$dir/strbuf.o"
  gcc -O2 -fPIC "$@" -w -c "$CJSON/fpconv.c" -o "$dir/fpconv.o"
  g++ $FLAGS -O2 -fPIC -shared -DSPYMAGIC_HOST -I test -I "$headers" "$@" \
    spymagic/src/core.cpp spymagic/src/spymagic.cpp spymagic/src/storage_file.cpp test/host/spymagic_host.cpp \
    "$dir/lua_cjson.o" "$dir/strbuf.o" "$dir/fpconv.o" -o "$dir/spymagic_host.so"
}
build lua51 /usr/include/lua5.1
build luajit "$LUAJIT_DIR/src"
build asan /usr/include/lua5.1 $SANITIZE
build legacy /usr/include/lua5.1 -DSPYMAGIC_HOST_LEGACY

run() { # run <dir with spymagic_host.so> <interpreter...>
  local dir=$1
  shift
  mkdir -p "$WORK/files"
  echo "== $*"
  LUA_PATH="./?.lua" LUA_CPATH="$WORK/$dir/?.so" "$@" test/host.lua "$WORK/files"
}
run lua51 lua5.1
run luajit "$LUAJIT"
run luajit "$LUAJIT" -joff
echo "== Defold 1.14.1 declaration and events"
run legacy lua5.1

echo "== ASan + UBSan, lua5.1"
asan=$(g++ -print-file-name=libasan.so)
ubsan=$(g++ -print-file-name=libubsan.so)
LD_PRELOAD="$asan $ubsan" ASAN_OPTIONS=detect_leaks=0 run asan lua5.1

echo "all host tests passed"
