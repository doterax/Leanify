# Highway in Leanify

Source: https://github.com/google/highway, commit `271a9a0ed9de1232d9117f1572c3fe28f8542ec1` (version 1.3.0, the
submodule of jpegli at the commit in `../jpegli/LEANIFY.md`). License: Apache-2.0 or BSD-3-Clause (`LICENSE`).

Taken: `hwy/*.h`, the op headers for the portable targets (`hwy/ops/emu128-inl.h`, `scalar-inl.h` and the shared
ones), and the sources jpegli links: `abort.cc`, `aligned_allocator.cc`, `per_target.cc`, `print.cc`, `targets.cc`.
The headers of the x86, Arm, RISC-V, PowerPC, LoongArch and WebAssembly targets are left out: Leanify builds
Highway with `HWY_COMPILE_ONLY_EMU128` only. No source file is changed.
