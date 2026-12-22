# Meter Gomoku 4.64 · Rapfi

这里提供桌面版使用的 Rapfi 引擎源码、配置、权重、五种 Windows 构建和构建脚本。桌面端的界面及授权模块不公开。

[下载桌面版](https://github.com/xiaoxu4452/Meter-Gomoku-AI-trainer-Line-Version/releases/latest) · [官网及网页版](https://xiaoxu4452.github.io/Meter-Gomoku/)

桌面版授权请联系 QQ 2166131315，交流群 1078273227、669067795。请私聊发送机器码。Rapfi 引擎可独立运行，无需桌面程序的授权码。

## Engine builds

Rapfi is distributed under [GPLv3](rapfi-native/COPYING-GPLv3.txt). See [notices](rapfi-native/NOTICE.txt) for upstream sources and weights. The application communicates with the separate engine process through its text protocol.

From the repository root on Windows with LLVM, MSVC and the Windows SDK installed, adjust toolchain paths in the script and run the following commands in PowerShell.

    ./tools/build-clangcl.ps1 -Out build/avx2 -Tag avx2 -Isa avx2
    ./tools/pack-rapfi-native.ps1

Available instruction sets include sse, avx2, avxvnni, avx512 and avx512vnni. The second command checks the distributed binaries against engines.json.
