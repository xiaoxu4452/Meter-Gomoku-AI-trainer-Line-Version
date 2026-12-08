# Reference build script for the main trainer ("Desktop GomokuTrainer.exe").
# Same toolchain and link libs as build-review.ps1, minus /DGB_REVIEW_APP, so the
# trainer keeps its own caption and version resource instead of the review ones.
# The paths below mirror the authoring tree (a sibling desktop-connect tree and a
# sibling "Meter Gomoku New" output folder); adjust them for your own layout.
# Output: ..\..\Meter Gomoku New\Desktop GomokuTrainer.exe  +  ..\..\Meter Gomoku New\calc\ui.pak
$ErrorActionPreference = 'Stop'

$ROOT = Split-Path -Parent $PSScriptRoot
$SRC  = Join-Path $ROOT 'desktop-connect\src'
$W2   = Join-Path $ROOT 'webview2'
$OBJ  = Join-Path $ROOT 'build\obj'
$PUB  = Join-Path (Split-Path -Parent $ROOT) 'Meter Gomoku New'
$EXE  = Join-Path $PUB 'Desktop GomokuTrainer.exe'

$MSVC = 'C:\Program Files\Microsoft Visual Studio\18\Community\VC\Tools\MSVC\14.52.37025'
$SDKI = 'C:\Program Files (x86)\Windows Kits\10\Include\10.0.26100.0'
$SDKL = 'C:\Program Files (x86)\Windows Kits\10\Lib\10.0.26100.0'
$SDKB = 'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64'
$NODE = 'C:\Users\harve\.workbuddy\binaries\node\versions\22.23.4-6\node.exe'

New-Item -ItemType Directory -Force -Path $OBJ, $PUB, (Join-Path $PUB 'calc') | Out-Null

$env:INCLUDE = "$MSVC\include;$SDKI\ucrt;$SDKI\um;$SDKI\shared;$SDKI\winrt;$SDKI\cppwinrt"
$env:LIB = "$MSVC\lib\x64;$SDKL\ucrt\x64;$SDKL\um\x64"

$CL = Join-Path $MSVC 'bin\Hostx64\x64\cl.exe'
$LK = Join-Path $MSVC 'bin\Hostx64\x64\link.exe'
$RC = Join-Path $SDKB 'rc.exe'

# 1) resources (icon + manifest + version). No /DGB_REVIEW_APP, so icon.rc takes the
#    trainer branch and the version resource describes the trainer, not the review app.
Push-Location $SRC
try {
  & $RC /nologo "/fo$OBJ\icon-trainer.res" 'icon.rc'
  if ($LASTEXITCODE -ne 0) { throw 'rc.exe failed' }
} finally { Pop-Location }
Write-Host '[trainer] resources built'

# 2) compile (/DGB_SUITE_ENGINE enables the EngineWatchdog in host.cpp)
$OPT = @('/O2','/Oi','/Ot','/Ob3','/GL','/Gy','/Gw','/Zc:inline')
& $CL /nologo /c @OPT /MT /EHsc /std:c++17 /utf-8 /DUNICODE /D_UNICODE /DNDEBUG /DGB_SUITE_ENGINE `
  "/I$W2\include" "/Fo$OBJ\host-trainer.obj" "$SRC\host.cpp"
if ($LASTEXITCODE -ne 0) { throw 'host.cpp compile failed' }

& $CL /nologo /c @OPT /MT /EHsc /std:c++17 /utf-8 /DUNICODE /D_UNICODE /DNDEBUG `
  "/Fo$OBJ\engine_host_trainer.obj" "$SRC\engine_host.cpp"
if ($LASTEXITCODE -ne 0) { throw 'engine_host.cpp compile failed' }
Write-Host '[trainer] compiled'

# 3) link
& $LK /nologo /SUBSYSTEM:WINDOWS /MANIFEST:NO /LTCG /OPT:REF /OPT:ICF /MACHINE:X64 `
  /DYNAMICBASE /NXCOMPAT /HIGHENTROPYVA `
  "$W2\x64\WebView2LoaderStatic.lib" `
  "/OUT:$EXE" "$OBJ\host-trainer.obj" "$OBJ\engine_host_trainer.obj" "$OBJ\icon-trainer.res" `
  user32.lib gdi32.lib ole32.lib oleaut32.lib uuid.lib shell32.lib shlwapi.lib `
  ws2_32.lib advapi32.lib comctl32.lib comdlg32.lib gdiplus.lib dwmapi.lib winmm.lib
if ($LASTEXITCODE -ne 0) { throw 'link failed' }
Get-Item $EXE | Select-Object FullName, Length, LastWriteTime | Format-List

# 4) encrypt + pack UI (same key as ui_crypto.h)
& $NODE "$ROOT\tools\encrypt-connect-ui.js" --out (Join-Path $PUB 'calc')
if ($LASTEXITCODE -ne 0) { throw 'ui.pak pack failed' }

Write-Host "[trainer] done -> $EXE"
