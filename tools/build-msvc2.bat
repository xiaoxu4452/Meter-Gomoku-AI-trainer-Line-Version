@echo off
rem build-msvc2.bat <outdir> <tag> [extra cl flags]
rem Same as build-msvc.bat but sets the MSVC/UCRT environment directly: vcvars64.bat
rem calls reg.exe, which the sandbox blocks.
setlocal
set VCTOOLS=C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\MSVC\14.52.37025
set SDKINC=C:\Program Files (x86)\Windows Kits\10\Include\10.0.26100.0
set SDKLIB=C:\Program Files (x86)\Windows Kits\10\Lib\10.0.26100.0
set PATH=%VCTOOLS%\bin\Hostx64\x64;%PATH%
set INCLUDE=%VCTOOLS%\include;%SDKINC%\ucrt;%SDKINC%\shared;%SDKINC%\um;%SDKINC%\winrt;%SDKINC%\cppwinrt
set LIB=%VCTOOLS%\lib\x64;%SDKLIB%\ucrt\x64;%SDKLIB%\um\x64
set SRC=C:\Users\harve\Desktop\Meter-Gomoku-AI-trainer-Line-Version\rapfi
set OUT=%~1
set TAG=%~2
shift
shift
if not exist "%OUT%\obj" mkdir "%OUT%\obj"
cd /d "%SRC%"

cl /nologo /c /std:c++17 /O2 /GL /EHsc /MT /DNDEBUG /DNO_COMMAND_MODULES /DMULTI_THREADING ^
 /DUSE_SSE /DUSE_AVX2 /DUSE_AVX512 /DUSE_VNNI ^
 /D__SSE3__ /D__SSSE3__ /D__SSE4_1__ /D__AVX__ /D__AVX2__ /D__FMA__ /D__AVX512F__ /D__AVX512DQ__ /D__AVX512BW__ /D__AVX512VNNI__ ^
 /arch:AVX512 /MP /utf-8 /Fo"%OUT%\obj\\" ^
 /I. /Iexternal\cpptoml\include /Iexternal\simde\include /Iexternal\lz4\include ^
 command\argutils.cpp command\benchmark.cpp command\command.cpp command\dbcommand.cpp command\gomocup.cpp ^
 core\compressor.cpp core\hash.cpp core\iohelper.cpp core\utils.cpp core\platform.cpp core\version.cpp ^
 database\dbclient.cpp database\dbconfig.cpp database\dbutils.cpp database\dbtypes.cpp database\renlib.cpp database\yxdbstorage.cpp ^
 eval\classicalpolicy.cpp eval\eval.cpp eval\evalconfig.cpp eval\evaluator.cpp eval\mix9svqnnue.cpp eval\mix10nnue.cpp ^
 game\board.cpp game\movegen.cpp game\pattern.cpp ^
 search\hashtable.cpp search\movepick.cpp search\opening.cpp search\searchcommon.cpp search\searchconfig.cpp search\searchengine.cpp search\searchoutput.cpp search\searchthread.cpp search\timecontrol.cpp search\vct.cpp ^
 search\ab\history.cpp search\ab\search.cpp search\mcts\node.cpp ^
 config.cpp internalConfig.cpp main.cpp ^
 external\lz4\src\lz4_all.c external\lz4\src\xxhash.c %* || exit /b 1

cl /nologo /c /std:c++17 /O2 /GL /EHsc /MT /DNDEBUG /DNO_COMMAND_MODULES /DMULTI_THREADING ^
 /DUSE_SSE /DUSE_AVX2 /DUSE_AVX512 /DUSE_VNNI ^
 /D__SSE3__ /D__SSSE3__ /D__SSE4_1__ /D__AVX__ /D__AVX2__ /D__FMA__ /D__AVX512F__ /D__AVX512DQ__ /D__AVX512BW__ /D__AVX512VNNI__ ^
 /arch:AVX512 /MP /utf-8 /Fo"%OUT%\obj\mcts_search.obj" /I. /Iexternal\cpptoml\include /Iexternal\simde\include /Iexternal\lz4\include ^
 search\mcts\search.cpp || exit /b 1

link /nologo /LTCG /OPT:REF /OPT:ICF /OUT:"%OUT%\rapfi-%TAG%.exe" "%OUT%\obj\*.obj" ^
 libcpmt.lib libcmt.lib oldnames.lib kernel32.lib user32.lib gdi32.lib winspool.lib shell32.lib ole32.lib oleaut32.lib uuid.lib comdlg32.lib advapi32.lib || exit /b 1
echo built %OUT%\rapfi-%TAG%.exe
