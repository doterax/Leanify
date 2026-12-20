# jpegli in Leanify

Source: https://github.com/google/jpegli, commit `c7d342c25d3587ac0110c915989ad94f414b6c8d` (2026-11-18). License:
BSD-3-Clause (`LICENSE`, `PATENTS`).

Taken: the sources of the `jpegli` library (`lib/jpegli/*.cc|h` as listed in `JPEGLI_INTERNAL_JPEGLI_SOURCES` of
`lib/jpegli_lists.cmake`) and the headers of `lib/base`. Not taken: `libjpeg_wrapper.cc` (it would define the libjpeg
API `jpeg_*`, which mozjpeg already provides), tests, tools, `cms`, `extras`, `threads`.

Built against mozjpeg's `jpeglib.h` (`-I lib/mozjpeg`, `JPEG_LIB_VERSION` 62, as jpegli's default build), so the
program has one definition of the libjpeg structures; only the `jpegli_*` API is called. Highway is built for its
portable 128-bit target only (`HWY_COMPILE_ONLY_EMU128`), with `-ffp-contract=off` (`/fp:precise` with MSVC), so that
the output does not depend on the CPU.

Local change:

- `lib/jpegli/quant.cc`: `DistanceToScale` and `ScaleToDistance` call a deterministic `DeterministicPow` instead of
  `std::pow`, whose last bit differs between C libraries and would change the quantization tables.
