# build-clangcl.ps1 -- PowerShell port of tools/build-clangcl.bat
#
# Why: the .bat loses its arguments when invoked from Git Bash (quoting/backslash
# mangling), and relative %OUT% breaks after `cd /d %SRC%`. This port keeps the
# exact same flags/toolchain so results stay comparable with the shipping build.
#
# usage:
#   powershell -ExecutionPolicy Bypass -File tools/build-clangcl.ps1 `
#     -Out  "_engine_bench/build/cand" -Tag "cand" [-Extra @("-march=znver4")] [-Pgo "use"]
param(
  [Parameter(Mandatory = $true)][string]$Out,
  [Parameter(Mandatory = $true)][string]$Tag,
  [string[]]$Extra = @(),
  [string]$Pgo = "",
  [string]$Src = "",
  [ValidateSet("sse","avx2","avxvnni","avx512","avx512vnni")][string]$Isa = "avx512vnni",
  [switch]$Modules
)

$ErrorActionPreference = "Stop"
$LLVM = if ($env:RAPFI_LLVM_BIN) { $env:RAPFI_LLVM_BIN } else { "C:\Users\harve\llvm-portable\LLVM\bin" }
$VCTOOLS = "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\MSVC\14.52.37025"
$SDKINC = "C:\Program Files (x86)\Windows Kits\10\Include\10.0.26100.0"
$SDKLIB = "C:\Program Files (x86)\Windows Kits\10\Lib\10.0.26100.0"
# Resolve the source tree from this script's own location: the Desktop folder name
# contains a non-ASCII hyphen, so a hardcoded literal silently fails Test-Path.
if ($Src) { $SRC = (Resolve-Path -LiteralPath $Src).Path } else { $SRC = (Resolve-Path (Join-Path $PSScriptRoot "..\rapfi")).Path }
$CC = Join-Path $LLVM "clang-cl.exe"
if (-not (Test-Path $CC)) { throw "clang-cl not found: $CC" }

$env:PATH = "$LLVM;$VCTOOLS\bin\Hostx64\x64;$env:PATH"
$env:INCLUDE = "$VCTOOLS\include;$SDKINC\ucrt;$SDKINC\shared;$SDKINC\um;$SDKINC\winrt;$SDKINC\cppwinrt"
$env:LIB = "$VCTOOLS\lib\x64;$SDKLIB\ucrt\x64;$SDKLIB\um\x64"

$outAbs = if ([System.IO.Path]::IsPathRooted($Out)) { [System.IO.Path]::GetFullPath($Out) } else { [System.IO.Path]::GetFullPath((Join-Path $PWD $Out)) }
$obj = Join-Path $outAbs "obj"
New-Item -ItemType Directory -Force -Path $obj | Out-Null
$exe = Join-Path $outAbs "rapfi-$Tag.exe"
$pgoFlags = @()
if ($Pgo -eq "gen") { $pgoFlags = @("/clang:-fprofile-instr-generate") }
elseif ($Pgo -eq "use") { $pgoFlags = @("/clang:-fprofile-instr-use=$SRC\default.profdata") }

Write-Output "SRC=[$SRC] len=$($SRC.Length) exist=$(Test-Path -LiteralPath $SRC)"
Push-Location -LiteralPath $SRC
# clang-cl writes warnings to stderr; with $ErrorActionPreference=Stop PowerShell
# turns those into terminating NativeCommandError, so only the exit code is trusted.
$ErrorActionPreference = "Continue"
try {
  & $CC /nologo /O2 /MT /DNDEBUG /Iexternal\lz4\include /c external\lz4\src\lz4_all.c "/Fo$obj\lz4_all.obj"
  if ($LASTEXITCODE) { throw "lz4 build failed" }
  & $CC /nologo /O2 /MT /DNDEBUG /Iexternal\lz4\include /c external\lz4\src\xxhash.c "/Fo$obj\xxhash.obj"
  if ($LASTEXITCODE) { throw "xxhash build failed" }

  $srcs = @(
    "command\argutils.cpp","command\benchmark.cpp","command\command.cpp","command\dbcommand.cpp","command\gomocup.cpp",
    "core\compressor.cpp","core\hash.cpp","core\iohelper.cpp","core\utils.cpp","core\platform.cpp","core\version.cpp",
    "database\dbarena.cpp","database\dbclient.cpp","database\dbconfig.cpp","database\dbkeycodec.cpp","database\dbsweep.cpp","database\dbutils.cpp","database\dbtypes.cpp","database\dbwal.cpp","database\dbwriterlock.cpp","database\durablefile.cpp","database\nativeexchange.cpp","database\nativeformat.cpp","database\nativemanifest.cpp","database\nativerun.cpp","database\randomaccessfile.cpp","database\rapfidbstorage.cpp","database\renlib.cpp","database\yxdbcompressor.cpp","database\yxdbformat.cpp","database\yxdbstorage.cpp",
    "eval\classicalpolicy.cpp","eval\eval.cpp","eval\evalconfig.cpp","eval\evaluator.cpp","eval\mix9svqnnue.cpp","eval\mix10nnue.cpp",
    "game\board.cpp","game\movegen.cpp","game\pattern.cpp",
    "search\hashtable.cpp","search\movepick.cpp","search\opening.cpp","search\searchcommon.cpp","search\searchconfig.cpp","search\searchengine.cpp","search\searchoutput.cpp","search\searchthread.cpp","search\timecontrol.cpp","search\vct.cpp",
    "search\ab\history.cpp","search\ab\search.cpp","search\mcts\node.cpp","search\mcts\search.cpp",
    "config.cpp","internalConfig.cpp","main.cpp"
  )
  # ISA tiers mirror CMakePresets (x64-*-SSE / AVX2 / AVXVNNI / AVX512 / AVX512-VNNI).
  # Only USE_* macros are set by hand; the feature macros (__AVX2__, __AVX512F__ ...)
  # are left to the compiler so a tier can never claim an instruction set the
  # /arch switch does not enable.
  switch ($Isa) {
    "sse"     { # true x86-64 baseline (SSE2 only): runs on every Intel/AMD x64 CPU, incl. pre-SSE4.1 Core 2 / K10
                $defs = @("/DUSE_SSE"); $arch = @("/arch:SSE2") }
    "avx2"    { $defs = @("/DUSE_SSE", "/DUSE_AVX2");                      $arch = @("/arch:AVX2") }
    "avxvnni" { $defs = @("/DUSE_SSE", "/DUSE_AVX2", "/DUSE_VNNI");        $arch = @("/arch:AVX2", "/clang:-mavxvnni") }
    "avx512"  { $defs = @("/DUSE_SSE", "/DUSE_AVX2", "/DUSE_AVX512");      $arch = @("/arch:AVX512", "/clang:-mavx512vl") }
    default   { $defs = @("/DUSE_SSE", "/DUSE_AVX2", "/DUSE_AVX512", "/DUSE_VNNI");
                $arch = @("/arch:AVX512", "/clang:-mavx512vl", "/clang:-mavx512vnni", "/clang:-mprefer-vector-width=512") }
  }
  $common = @(
    "/nologo","-fuse-ld=lld","/clang:-std=c++17","/O2","/clang:-O3","/clang:-ffp-contract=off","/clang:-flto=thin",
    "/MT","/EHsc","/DNDEBUG","/DNOMINMAX","/DMULTI_THREADING"
  ) + $defs + $pgoFlags + $arch + @(
    "/utf-8","/I.","/Iexternal\cpptoml\include","/Iexternal\cxxopts\include","/Iexternal\simde\include","/Iexternal\lz4\include"
  )
  # Command modules (bench/tuning/selfplay/...) need COMMAND_MODULES on the command line;
  # the CMake build sets it the same way when NO_COMMAND_MODULES is off.
  if ($Modules) { $common = @("/DCOMMAND_MODULES") + $common }
  else { $common = @("/DNO_COMMAND_MODULES") + $common }
  $link = @("/Fe:$exe","/link","/LTCG:thin","/OPT:REF","/OPT:ICF",
    "kernel32.lib","user32.lib","advapi32.lib","shell32.lib","ole32.lib","oleaut32.lib","uuid.lib","gdi32.lib","winspool.lib","comdlg32.lib")
  $argv = $common + $srcs + @("$obj\lz4_all.obj","$obj\xxhash.obj") + $Extra + $link
  & $CC @argv
  if ($LASTEXITCODE) { throw "link failed" }
} finally { Pop-Location }

if (-not (Test-Path $exe)) { throw "no output: $exe" }
$size = (Get-Item $exe).Length
Write-Output "built $exe ($size bytes)"
