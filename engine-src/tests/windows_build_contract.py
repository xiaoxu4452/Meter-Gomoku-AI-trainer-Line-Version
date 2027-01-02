# SPDX-License-Identifier: GPL-3.0-only
"""Check that Windows presets reject a real 32-bit GCC target at configure time."""
import os
from pathlib import Path
import subprocess
import tempfile


def main():
    source = Path(__file__).resolve().parents[1]
    env = dict(os.environ)
    env.pop("MOMOKU_NNUE_WEIGHT", None)
    with tempfile.TemporaryDirectory(prefix="momoku-windows-build-") as tmp:
        build = Path(tmp)
        # Compile the ABI probe as a 32-bit object without needing 32-bit runtime
        # libraries. CMake must detect the pointer size, not take a cached value.
        result = subprocess.run(
            ["cmake", "--preset", "release", "-B", str(build),
             "-DCMAKE_CXX_FLAGS=-m32", "-DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY",
             "-DMOMOKU_ENABLE_IPO=OFF", "-DMOMOKU_NNUE_TEST_WEIGHT="],
            cwd=source, env=env, text=True, encoding="utf-8", errors="replace",
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        )
        compiler_files = list((build / "CMakeFiles").glob("*/CMakeCXXCompiler.cmake"))
        assert len(compiler_files) == 1, result.stdout
        compiler = compiler_files[0].read_text(encoding="utf-8")
        assert 'set(CMAKE_CXX_SIZEOF_DATA_PTR "4")' in compiler, result.stdout
        assert result.returncode != 0, "32-bit Windows configure unexpectedly succeeded"
        assert "Windows builds require a 64-bit MinGW-w64 GCC target" in result.stdout, result.stdout
    print("PASS: real 32-bit GCC ABI rejected during Windows configuration")


if __name__ == "__main__":
    main()
