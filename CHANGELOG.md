# 0.5.2 (unreleased)

**Upgrading from 0.5.1**

+ PNG now keeps the colors of fully transparent pixels by default (see Behaviour changes below), so PNGs with
  transparent pixels may come out larger than before. Add `--lossy-transparent` for the old behaviour. Every format is
  now lossless unless a lossy option (`--lossy-transparent`, `--webp-lossy`, `--jpeg-lossy`, `--json-lossy`) is given.
+ Library caches (`-l`) made by older versions are not reused: the version is part of every cache entry.

## New formats

+ PDF documents ([#18](https://github.com/JayXon/Leanify/issues/18)). Files are rewritten as one revision: Flate
  streams recompressed by Zopfli, LZW streams converted to Flate, embedded JPEGs optimized losslessly, image
  predictors tuned, ASCII filters removed, duplicate images merged and, for PDF 1.5+, small objects packed into object
  streams. Attachments are optimized too, with their size and MD5 checksum updated (new option
  `--pdf-keep-embedded-files` turns this off). The result is re-read and compared with the original before it is
  written. Linearized (fast web view) files are linearized again; new option `--pdf-linearize never|always` writes
  every file without or with linearization. Encrypted, signed and damaged files are left untouched.
+ WebP images, lossless: lossless images and animation frames are re-encoded at maximum effort with libwebp 1.6.0,
  alpha planes of lossy images are re-encoded losslessly (and dropped when fully opaque), and EXIF, XMP, ICC profiles
  and unknown chunks are removed unless kept with `--keep-exif`, `--keep-xmp` or `--keep-icc`. Every re-encoded
  image is decoded and compared with the original before it is used. Lossy image data is never touched. With
  `--lossy-transparent`, the hidden colors of fully transparent pixels in lossless images may change, as for PNG.
+ WebP lossy mode, opt-in: `--webp-lossy <score>` re-encodes lossless still images as lossy at the lowest quality
  that keeps the given SSIMULACRA 2 score (90 visually lossless, 70 high quality), when that is smaller. Alpha stays
  lossless; lossy images and animations are never re-encoded. The metric is a deterministic port of libjxl's.
+ JPEG lossy mode, opt-in: `--jpeg-lossy <score>` re-encodes YCbCr and grayscale JPEGs with jpegli at the lowest
  quality that keeps the given SSIMULACRA 2 score against the input (90 visually lossless, 70 high quality), when
  that is smaller; metadata follows the usual `--keep-*` rules. The score is taken against the input, so each run
  can lose quality again. jpegli and Highway are built for one portable target, so the output is the same on every
  platform.

## Behaviour changes

+ PNG: the hidden colors of fully transparent pixels are now kept by default, so every format is lossless unless a
  lossy option is given. The new `--lossy-transparent` allows changing them, as the default did before; PNGs with
  transparent pixels may come out larger than with 0.5.1 unless it is given. `--png-lossless-transparent` is still
  accepted and wins over `--lossy-transparent`.

## New options

+ `--svg-force-utf8` converts SVG files in UTF-16, UTF-32 or ISO-8859-1 to UTF-8; `--svg-skip-non-utf8` leaves SVG
  files that are not in UTF-8 unchanged.

## Fixes

+ Fix: SVG and XML files in UTF-16 or UTF-32 lost their byte order mark, and SVG files lost the XML declaration even
  when it named an encoding other than UTF-8, so readers took the result for UTF-8 and misread it. The byte order
  mark is now kept, and so is a declaration that is still needed.
+ Fix: a file starting with `MZ` whose PE header offset (`e_lfanew`) is near 4 GB crashed Leanify: the bounds check
  wrapped around in 32-bit arithmetic. Found by the WebP fuzz seeds.

## Other

+ Fuzz targets for PDF and WebP (`fuzz_pdf`, `fuzz_webp`); both formats report a failed check of their own result to
  the fuzzer.

# 0.5.1 (2026-12-19)

+ Fix: a small JPEG declaring huge dimensions (e.g. 65471 x 63679 in 1.2 KB) made Leanify allocate gigabytes of
  memory. The decoded coefficients now count against the per-file decompression limit; larger images are left as
  they are.

+ Damaged JPEG files (truncated, corrupt data, extraneous bytes: anything the decoder warns about) are left unchanged.
  Before, the decoder filled the missing data with grey and Leanify wrote that out as a complete image; a tiny
  truncated file declaring a huge image also took seconds to process.

+ Fix: a tar archive without end-of-archive records, stored inside a ZIP after a member that shrank, grew by up to
  1 KB of zero padding. The ZIP was then usually left unoptimized.

+ Fix: undefined behaviour found by the sanitizers, with output unchanged: unaligned reads in zopfli's match
  comparisons and in UTF-16 / UTF-32 XML inside a container (which pugixml read in place); in the LZMA SDK used for
  SWF, unaligned loads and stores and a left shift of a negative value (both vendored code).

+ Fuzz targets for every format (`make fuzz`, see `fuzz/README.md`), run in CI with AddressSanitizer and
  UndefinedBehaviorSanitizer. Besides crashes, they fail when a result is larger than its input or when two runs
  differ.

+ Release builds: the macOS arm64 build is retried up to twice when GitHub has no runner free for it.


# 0.5.0 (2026-12-15)

Leanify 0.5.0 is the first big release of the maintained fork. It fixes many crashes and silent data-loss bugs on
malformed or unusual input (tar, ZIP, PE, SWF, JPEG, PNG/APNG, JSON, SVG, …). It adds WOFF and ICNS, and new options
to write to another file, keep the modification time, filter by extension and keep more metadata. It also ships Linux
and Windows ARM64 binaries. Building now needs a C++20 compiler.

**Upgrading from 0.4.x**

+ Building needs a C++20 compiler: gcc 11+, clang 12+, Apple Clang 13+ or Visual Studio 2019 16.11+.

+ The default maximum depth (`-d`) is 32, and decompressed data is limited per input file.

+ JSON output differs from 0.4.x: key order, duplicate keys and numbers are kept as written.

+ The exit code is non-zero when a file cannot be read or written or a path does not exist; scripts that ignored
  such errors now see them.

+ Library (`-l`) entries made by 0.4.x are not reused: the cache key includes the version.

## Security and data-loss fixes

+ Security and data-loss fixes: out-of-bounds reads and writes on malformed tar, Lua, PE, gzip, ZIP, ICO and PNG input;
  JPEG crash in parallel mode; encrypted ZIP members no longer modified.

+ Files are left untouched where changes would break them: signed PE files, PE files with appended data, JPEG with
  MPF data or data after the image, XML using DTD entities.

+ PE relocations are kept for images that support ASLR.

+ XML keeps processing instructions and significant whitespace; SVG defaults are kept in reused content.

+ Base64 in MIME, vCard and data URIs keeps its line layout and padding.

+ The library cache key covers every option that changes the output, and damaged entries are ignored.

+ Written files keep their permissions, symlinks and hard links; temp files no longer clash with existing files.

+ Fast mode (`-f`) no longer truncates JPEG files to 0 bytes (present since 2018).

+ Uncompressed SWF files inside archives are no longer corrupted when recompression does not help; a vCard photo
  line without a `:` at the end of the file no longer makes the result one byte larger.

+ More fixes for malformed or unusual input: a ZIP entry reaching into the central directory no longer crashes;
  concatenated tar archives (`cat a.tar b.tar`) keep the second archive; RDB keeps data after the last listed file;
  SWF colour-mapped lossless bitmaps are recompressed and DefineBitsJPEG4 keeps its DeblockParam; an LZMA SWF can no
  longer claim a huge decompressed size; PE files with overlapping sections are left unchanged.

+ SVG: `x`/`y` on `tspan` are kept (multi-line text), defaults are kept when an ancestor's `style` or a style sheet
  sets the property, and empty masks, patterns and other elements are kept when something refers to them.

+ Animated PNGs (APNG) are no longer garbled: the colour type, bit depth and palette that the other frames depend on
  are kept. Fixes https://github.com/JayXon/Leanify/issues/63.

+ UPX-packed and other PE files with data in the header area keep their headers: UPX executables built with MSVC
  no longer fail with "R6002 floating point support not loaded", and `upx -d` can still unpack them.
  Fixes https://github.com/JayXon/Leanify/issues/59.

## New formats

+ New format: WOFF fonts (`.woff`), also embedded in HTML/CSS/JS as `data:font/woff`,
  `data:application/font-woff` or `data:application/x-font-woff`. Fixes https://github.com/JayXon/Leanify/issues/24.

+ New format: Apple Icon Image (`.icns`). PNG images inside are leanified and the `TOC ` is updated.

## New options

+ New `-o <file>`: write the result to another file and leave the input unchanged (one input file only).
  Fixes https://github.com/JayXon/Leanify/issues/43.

+ New `--keep-mtime`: rewritten files keep their modification time.
  Fixes https://github.com/JayXon/Leanify/issues/35.

+ New `--ext-include` / `--ext-exclude`: process only, or skip, files with the given extensions.
  Fixes https://github.com/JayXon/Leanify/issues/74.

+ Keeping metadata: new `--keep-xmp` (JPEG and PNG), `--keep-iptc` (JPEG) and `--png-keep <chunks>` (any PNG
  chunk, e.g. `pHYs` for the DPI); `--keep-exif` also keeps the PNG `eXIf` chunk.
  Fixes https://github.com/JayXon/Leanify/issues/83 and https://github.com/JayXon/Leanify/issues/26.

## Behaviour changes

+ JSON is minified without reordering keys or changing numbers (big integers, decimal digits are kept exactly, and
  floats such as `1.0` stay floats).

+ Default maximum depth is 32, and decompressed data is limited per input file (zip bombs).

+ Exit code is non-zero when a file cannot be read or written or a path does not exist.

## Paths and output

+ Paths: wildcard patterns (`*`, `?`, `[...]`, `**`) work on every platform, also when quoted; non-ASCII paths
  given on the Windows command line no longer crash; an unreadable subdirectory is reported and skipped instead of
  aborting the run; a file given twice (or via hard links) is processed once; junction loops are not followed.

+ Warnings and verbose output from parallel workers (`-p`) no longer interleave within a line.

+ Non-ASCII names of embedded files (RDB entries, PE resources) are shown correctly on Windows; no iconv dependency.

## Build and platforms

+ Build: requires C++20 (gcc 11+, clang 12+, Visual Studio 2019 16.11+). Updated Taskflow to 4.1.0 and
  LodePNG to 20261207; zopfli/zopflipng are unchanged (already the latest fork sources).

+ Build: header dependencies in the Makefile, `build_gcc.bat` builds again, AddressSanitizer job in CI.

+ Windows on ARM64: release build (`leanify-windows-arm64.zip`), MinGW clang (MSYS2 CLANGARM64) and Visual Studio
  ARM64 configurations, both tested in CI. Windows builds need no DLLs beyond the system's (clang builds are now
  linked statically too), and CI checks it. Leanify.vcxproj builds again (it lacked formats/json.cpp).

+ macOS release builds run on macOS 11 and later.

+ Linux on ARM64: release build (`leanify-linux-arm64.tar.gz`), statically linked like the x86_64 build.


# 0.4.10 (2026-05-20)

+ Fixed library cache collisions between inputs sharing a prefix.


# 0.4.9 (2026-04-16)

+ Added JSON optimization (lossless and lossy).


# 0.4.6 - 0.4.8 (2026-03-05)

+ Added library of processed files (`-l`).

+ Added crash handling, error tracking and a completion message.

+ Added determinism and correctness test suite.


# 0.4.4 (2021-03-10)

+ Added concurrent mode to utilize power of all CPUs

# 0.4.3 (2015-11-25)

+ Added support for Data URI #14.

+ Added support for DWF format.

+ Updated zopfli to 1.0.1.

+ Updated LZMA to 15.12.

+ Updated mozjpeg to 3.1.

+ Updated TinyXML2 to 3.0.0.

+ Improved PNG optimization for some cases.

+ Improved ZIP optimization for some cases.

+ Improved SVG minifying.

+ Added option `--keep-exif`.

+ Bug fixes and optimizations.


# 0.4.2 (2014-11-07)

+ Added support for PE.

+ Added support for tar.

+ Added support for fb2.

+ Added support for removing SVG metadata.

+ New -d option to specify maximum recursive depth.

+ Updated TinyXML2 to 2.2.0

+ Enable SSE2 and Link Time Optimization.

+ Win: Added 64-bit build.

+ Win: More meaningful error message.

+ Linux, Mac: Fixed printing UTF16 string.

+ Other optimizations and bug fixes.


# 0.4.1 (2014-08-10)

+ Add support for JPEG.

+ Add support for SWF.

+ Add support for XML with UTF8-BOM.

+ Improved command line arguments handling.

+ Fix gzip checksum.


# 0.4.0 (2014-08-04)

+ First public release.
