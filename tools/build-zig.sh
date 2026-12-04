#!/usr/bin/env bash
# build-zig.sh <outdir> <tag> [extra clang flags...]
# Builds Rapfi from the mirror source with the zig-bundled clang (x86_64-windows-gnu),
# so a plain -march/-mprefer-vector-width sweep is possible without the MSVC toolchain.
set -euo pipefail

ZIG="C:/Users/harve/AppData/Local/Microsoft/WinGet/Packages/zig.zig_Microsoft.Winget.Source_8wekyb3d8bbwe/zig-x86_64-windows-0.16.0/zig.exe"
SRC="C:/Users/harve/Desktop/Meter-Gomoku-AI-trainer-Line-Version/rapfi"
OUT="$1"; TAG="$2"; shift 2

mkdir -p "$OUT/obj"
cd "$SRC"

CORE="command/argutils.cpp command/benchmark.cpp command/command.cpp command/dbcommand.cpp command/gomocup.cpp \
core/compressor.cpp core/hash.cpp core/iohelper.cpp core/utils.cpp core/platform.cpp core/version.cpp \
database/dbclient.cpp database/dbconfig.cpp database/dbutils.cpp database/dbtypes.cpp database/renlib.cpp database/yxdbstorage.cpp \
eval/classicalpolicy.cpp eval/eval.cpp eval/evalconfig.cpp eval/evaluator.cpp eval/mix9svqnnue.cpp eval/mix10nnue.cpp \
game/board.cpp game/movegen.cpp game/pattern.cpp \
search/hashtable.cpp search/movepick.cpp search/opening.cpp search/searchcommon.cpp search/searchconfig.cpp search/searchengine.cpp search/searchoutput.cpp search/searchthread.cpp search/timecontrol.cpp \
search/ab/history.cpp search/ab/search.cpp search/mcts/node.cpp search/mcts/search.cpp \
config.cpp internalConfig.cpp main.cpp"

# static C runtime objects (lz4 + xxhash), compiled once per build dir
if [ ! -f "$OUT/obj/lz4_all.o" ]; then
  "$ZIG" cc -O2 -Iexternal/lz4/include -c external/lz4/src/lz4_all.c -o "$OUT/obj/lz4_all.o"
  "$ZIG" cc -O2 -Iexternal/lz4/include -c external/lz4/src/xxhash.c   -o "$OUT/obj/xxhash.o"
fi

BASE=(-O3 -std=c++17 -DNDEBUG -DNO_COMMAND_MODULES -DMULTI_THREADING -ffp-contract=off
      -DUSE_SSE -DUSE_AVX2 -DUSE_AVX512 -DUSE_VNNI
      -I. -Iexternal/cpptoml/include -Iexternal/simde/include -Iexternal/lz4/include)

"$ZIG" c++ -target x86_64-windows-gnu "${BASE[@]}" "$@" \
  $CORE "$OUT/obj/lz4_all.o" "$OUT/obj/xxhash.o" \
  -static -o "$OUT/rapfi-$TAG.exe" 2> "$OUT/$TAG.log"

echo "built $OUT/rapfi-$TAG.exe"
ls -l "$OUT/rapfi-$TAG.exe"
