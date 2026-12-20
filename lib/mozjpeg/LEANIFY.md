# mozjpeg in Leanify

Source: https://github.com/mozilla/mozjpeg, tag `v3.3.1`. Only the files that Leanify builds are kept: the
transcoder (`jpeg_read_coefficients` / `jpeg_write_coefficients`), plus, for `--jpeg-lossy`, the decoder to pixels
(`jdapistd.c`, `jdmaster.c`, `jdmainct.c`, `jdpostct.c`, `jddctmgr.c`, `jidctint.c`, `jdsample.c`, `jdcolor.c` and the
files it includes).

Local changes:

- `jconfig.h` and `jconfigint.h` are written by hand (no CMake).
- `jmorecfg.h`: the optional features are turned off. Only the integer IDCT (`DCT_ISLOW_SUPPORTED`) is on, for the
  pixel decoder: it gives the same pixels on every platform. Smoothing, scaling, merged upsampling and color
  quantization stay off.
- `jpegint.h`: `JLONG` is `long long` instead of `long` (and `LEFT_SHIFT` shifts as `unsigned long long`), so
  that it has 64 bits on every platform, as it already had on Linux and macOS. With a 32-bit `long` (Windows, 32-bit
  targets), the integer IDCT overflows on extreme coefficients: undefined behaviour, and pixels that differed from the
  64-bit platforms.
