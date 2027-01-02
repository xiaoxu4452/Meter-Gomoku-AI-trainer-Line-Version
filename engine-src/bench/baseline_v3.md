# Momoku Bench v3 (Canonical Portable LTO Build)

This supersedes the GCC-only v2 result. The canonical local measurement is the
portable x64 MSVC 19.44 build with interprocedural optimization enabled.

## Fixed configuration

- Windows 11, Ryzen AI 9 H 365; energy saver disabled.
- Build label: `portable-lto` (`bench` preset).
- Threads=1, Hash=16 MiB, 15x15 no-forbidden-move fixture.
- Benchmark process pinned to logical CPU 2.
- Search signature: `0x44bbb1d473ca754b`; full bench signature:
  `0xdb342ca5237f8934`.

## Interpretation

Absolute one-second node counts still vary with boost and thermals. Compare
search-code candidates with `scripts/compare-bench.ps1`, alternating the
baseline and candidate for nine one-second pairs. The v3 build decision is
supported by a paired comparison in which `portable-no-lto` was `-6.13%`
versus `portable-lto` at the median pair.
