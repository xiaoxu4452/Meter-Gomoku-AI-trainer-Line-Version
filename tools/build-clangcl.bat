@echo off
rem build-clangcl.bat <outdir> <tag> [extra clang-cl flags]
rem Rebuilds Rapfi with the same portable clang-cl 23.1.3 used for the shipping
rem binaries, so build-flag experiments are directly comparable to the release.
rem ThinLTO on, static CRT (/MT), AVX512+VNNI, no command modules.
rem NOTE: %* is not affected by SHIFT, so extra args are collected explicitly.
setlocal
rem RAPFI_LLVM_BIN substitutes a different clang-cl toolchain for the release one.
if defined RAPFI_LLVM_BIN (set LLVM=%RAPFI_LLVM_BIN%) else (set LLVM=C:\Users\harve\llvm-portable\LLVM\bin)
set VCTOOLS=C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\MSVC\14.52.37025
set SDKINC=C:\Program Files (x86)\Windows Kits\10\Include\10.0.26100.0
set SDKLIB=C:\Program Files (x86)\Windows Kits\10\Lib\10.0.26100.0
set PATH=%LLVM%;%VCTOOLS%\bin\Hostx64\x64;%PATH%
set INCLUDE=%VCTOOLS%\include;%SDKINC%\ucrt;%SDKINC%\shared;%SDKINC%\um;%SDKINC%\winrt;%SDKINC%\cppwinrt
set LIB=%VCTOOLS%\lib\x64;%SDKLIB%\ucrt\x64;%SDKLIB%\um\x64
set SRC=C:\Users\harve\Desktop\Meter-Gomoku-AI-trainer-Line-Version\rapfi
set OUT=%~1
set TAG=%~2
shift
shift
rem Extra flags come from the RAPFI_EXTRA environment variable: cmd splits
rem batch positional arguments on '=', which corrupts flags like -march=znver4.
set EXTRA=%RAPFI_EXTRA%
rem PGO: set RAPFI_PGOFLAGS to the instrumentation or use flags (empty = plain build).
set PGOFLAGS=%RAPFI_PGOFLAGS%
if not exist "%OUT%" mkdir "%OUT%"
cd /d "%SRC%"
if not exist "%OUT%\obj" mkdir "%OUT%\obj"
clang-cl /nologo /O2 /MT /DNDEBUG /Iexternal\lz4\include /c external\lz4\src\lz4_all.c /Fo"%OUT%\obj\lz4_all.obj" || exit /b 1
clang-cl /nologo /O2 /MT /DNDEBUG /Iexternal\lz4\include /c external\lz4\src\xxhash.c /Fo"%OUT%\obj\xxhash.obj" || exit /b 1

clang-cl /nologo -fuse-ld=lld /clang:-std=c++17 /O2 /clang:-O3 /clang:-ffp-contract=off /clang:-flto=thin /MT /EHsc /DNDEBUG ^
 /DNO_COMMAND_MODULES /DMULTI_THREADING /DUSE_SSE /DUSE_AVX2 /DUSE_AVX512 /DUSE_VNNI ^
 /D__SSE3__ /D__SSSE3__ /D__SSE4_1__ /D__AVX__ /D__AVX2__ /D__FMA__ /D__AVX512F__ /D__AVX512DQ__ /D__AVX512BW__ /D__AVX512VNNI__ ^
 %PGOFLAGS% /arch:AVX512 /clang:-mavx512vl /clang:-mavx512vnni /clang:-mprefer-vector-width=512 /utf-8 ^
 /I. /Iexternal\cpptoml\include /Iexternal\simde\include /Iexternal\lz4\include ^
 command\argutils.cpp command\benchmark.cpp command\command.cpp command\dbcommand.cpp command\gomocup.cpp ^
 core\compressor.cpp core\hash.cpp core\iohelper.cpp core\utils.cpp core\platform.cpp core\version.cpp ^
 database\dbclient.cpp database\dbconfig.cpp database\dbutils.cpp database\dbtypes.cpp database\renlib.cpp database\yxdbstorage.cpp ^
 eval\classicalpolicy.cpp eval\eval.cpp eval\evalconfig.cpp eval\evaluator.cpp eval\mix9svqnnue.cpp eval\mix10nnue.cpp ^
 game\board.cpp game\movegen.cpp game\pattern.cpp ^
 search\hashtable.cpp search\movepick.cpp search\opening.cpp search\searchcommon.cpp search\searchconfig.cpp search\searchengine.cpp search\searchoutput.cpp search\searchthread.cpp search\timecontrol.cpp ^
 search\ab\history.cpp search\ab\search.cpp search\mcts\node.cpp search\mcts\search.cpp ^
 config.cpp internalConfig.cpp main.cpp ^
 "%OUT%\obj\lz4_all.obj" "%OUT%\obj\xxhash.obj" %EXTRA% ^
 /Fe:"%OUT%\rapfi-%TAG%.exe" /link /LTCG:thin /OPT:REF /OPT:ICF kernel32.lib user32.lib advapi32.lib shell32.lib ole32.lib oleaut32.lib uuid.lib gdi32.lib winspool.lib comdlg32.lib || exit /b 1
echo built %OUT%\rapfi-%TAG%.exe
