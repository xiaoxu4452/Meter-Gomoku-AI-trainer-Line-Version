#!/usr/bin/env python3
"""Build the five Meter Gomoku fused engine variants with MinGW-w64 GCC.

IMPORTANT: keep momoku_core on baseline x86-64 flags (no global -mavx2).
Global -mavx2 on momoku_core triggers an intermittent startup access violation (0xC0000005)
and gives no NPS gain over official core flags; NNUE AVX2/VNNI/AVX-512 kernels are compiled
per-ISA by CMake via MOMOKU_NNUE_ISA (passed PRIVATE to momoku_nnue, as upstream intends).

Usage:
  python build_engines.py --gcc C:/mgw/bin/g++.exe --out <output_dir>
"""
import argparse, os, subprocess

def main():
    ap = argparse.ArgumentParser()
    here = os.path.dirname(os.path.abspath(__file__))
    ap.add_argument("--src", default=os.path.join(here, "..", "engine-src"))
    ap.add_argument("--gcc", default="C:/mgw/bin/g++.exe")
    ap.add_argument("--gcc-c", default="C:/mgw/bin/gcc.exe")
    ap.add_argument("--cmake", default="cmake")
    ap.add_argument("--jobs", default="10")
    ap.add_argument("--label-prefix", default="meter467")
    ap.add_argument("--out", required=True)
    a = ap.parse_args()
    src = os.path.abspath(a.src)
    out = os.path.abspath(a.out)
    os.makedirs(out, exist_ok=True)
    isas = {"sse": "SSE", "avx2": "AVX2", "avxvnni": "AVX2VNNI", "avx512": "AVX512", "avx512vnni": "AVX512VNNI"}
    for v, isa in isas.items():
        b = os.path.join(out, "build-" + v)
        cfg = [a.cmake, "-G", "Ninja", "-S", src, "-B", b,
               "-DCMAKE_BUILD_TYPE=Release",
               "-DCMAKE_C_COMPILER=" + os.path.abspath(a.gcc_c),
               "-DCMAKE_CXX_COMPILER=" + os.path.abspath(a.gcc),
               "-DCMAKE_CXX_FLAGS=", "-DCMAKE_CXX_FLAGS_RELEASE=-O3 -DNDEBUG",
               "-DCMAKE_EXE_LINKER_FLAGS=-static",
               "-DMOMOKU_NNUE_ISA=" + isa, "-DMOMOKU_ENABLE_IPO=ON",
               "-DBUILD_TESTING=OFF", "-DMOMOKU_BUILD_LABEL=" + a.label_prefix + "-" + v]
        subprocess.run(cfg, check=True)
        subprocess.run([a.cmake, "--build", b, "-j", a.jobs], check=True)
        import shutil
        produced = os.path.join(b, "bin", "release", "momok_0.0.9_nnue_release.exe")
        shutil.copy2(produced, os.path.join(out, f"RapfiEngine-{v}.exe"))
        print("built", f"RapfiEngine-{v}.exe")

if __name__ == "__main__":
    main()
