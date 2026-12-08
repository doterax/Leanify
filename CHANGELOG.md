# Unreleased

+ Security and data-loss fixes: out-of-bounds reads and writes on malformed tar, Lua, PE, gzip, ZIP, ICO and PNG input;
  JPEG crash in parallel mode; encrypted ZIP members no longer modified.

+ JSON is minified without reordering keys or changing numbers (big integers, decimal digits are kept exactly, and
  floats such as `1.0` stay floats).

+ Files are left untouched where changes would break them: signed PE files, PE files with appended data, JPEG with
  MPF data or data after the image, XML using DTD entities.

+ PE relocations are kept for images that support ASLR.

+ XML keeps processing instructions and significant whitespace; SVG defaults are kept in reused content.

+ Base64 in MIME, vCard and data URIs keeps its line layout and padding.

+ The library cache key covers every option that changes the output, and damaged entries are ignored.

+ Written files keep their permissions, symlinks and hard links; temp files no longer clash with existing files.

+ Default maximum depth is 32, and decompressed data is limited per input file (zip bombs).

+ Fast mode (`-f`) no longer truncates JPEG files to 0 bytes (present since 2018).

+ Uncompressed SWF files inside archives are no longer corrupted when recompression does not help; a vCard photo
  line without a `:` at the end of the file no longer makes the result one byte larger.

+ Warnings and verbose output from parallel workers (`-p`) no longer interleave within a line.

+ Exit code is non-zero when a file cannot be read or written or a path does not exist.

+ Paths: wildcard patterns (`*`, `?`, `[...]`, `**`) work on every platform, also when quoted; non-ASCII paths
  given on the Windows command line no longer crash; an unreadable subdirectory is reported and skipped instead of
  aborting the run; a file given twice (or via hard links) is processed once; junction loops are not followed.

+ Build: requires C++20 (gcc 11+, clang 12+, Visual Studio 2019 16.11+). Updated Taskflow to 4.1.0 and
  LodePNG to 20261207; zopfli/zopflipng are unchanged (already the latest fork sources).

+ Build: header dependencies in the Makefile, `build_gcc.bat` builds again, AddressSanitizer job in CI.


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
