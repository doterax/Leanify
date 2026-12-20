Leanify [![CI](https://github.com/doterax/Leanify/actions/workflows/ci.yml/badge.svg)](https://github.com/doterax/Leanify/actions) [![Download](https://img.shields.io/github/downloads/doterax/Leanify/total.svg)](https://github.com/doterax/Leanify/releases) [![Latest Release](https://img.shields.io/github/release/doterax/Leanify.svg)](https://github.com/doterax/Leanify/releases/latest) [![GitHub license](https://img.shields.io/github/license/doterax/Leanify.svg)](LICENSE)
=======

Leanify is a lossless file minifier. It removes data a file does not need (debug information, comments, metadata
and so on) and recompresses what is compressed, so the file gets smaller without losing image quality or content.
It also works on files nested in other files, such as a PNG inside an APK inside a ZIP.

This is the maintained fork of [JayXon/Leanify](https://github.com/JayXon/Leanify). See [What's new in this fork](#whats-new-in-this-fork)
and the [changelog](CHANGELOG.md).


## Download

Get the latest version from the [releases page](https://github.com/doterax/Leanify/releases/latest). Each archive
holds one executable, with no installer and no dependencies:

| Platform | Archive |
| --- | --- |
| Windows x64 | `leanify-windows-x86_64.zip` |
| Windows on ARM64 | `leanify-windows-arm64.zip` |
| macOS, Apple Silicon (macOS 11+) | `leanify-macos-arm64.tar.gz` |
| macOS, Intel (macOS 11+) | `leanify-macos-x86_64.tar.gz` |
| Linux x86_64 (static, any distribution) | `leanify-linux-x86_64.tar.gz` |
| Linux ARM64 (static, any distribution) | `leanify-linux-arm64.tar.gz` |

Extract the archive and put `leanify` (`leanify.exe` on Windows) somewhere on your `PATH`. On macOS you may have to
allow the downloaded binary first: `xattr -d com.apple.quarantine leanify`.

To build it yourself, see [Compiling](#compiling).


## Quick start

```
leanify image.png                     # optimize one file in place
leanify -p photos                     # a whole directory, on all CPU cores
leanify -o small.jpg big.jpg          # write the result to another file, keep the input
leanify --ext-include png,jpg site    # only PNG and JPEG files under site
leanify -l "*" -p assets              # reuse earlier results for files seen before
```

A file is only rewritten when the result is smaller. See [Usage](#usage) for every option.


## Features

* Lossless: images look exactly the same, documents and archives keep their content. Lossy modes are opt-in only
  (lossy JSON numbers, changing the hidden colour of fully transparent pixels, see [Usage](#usage)).
* Recursive: files inside containers are optimized too (e.g. a [PNG] inside an [APK] inside a [ZIP]).
* A wide variety of [file formats](#file-formats), recognized by their content, not by their name.
* One executable with no external dependencies, for Windows, macOS and Linux on x64 and ARM64.
* Directories are processed recursively, and wildcard patterns work on every platform.
* Parallel processing (`-p`) and a cache of processed files (`-l`).
* Safe writes: a file is replaced atomically, and only when the result is smaller.


## What's new in this fork

* **Hardened against bad input.** Malformed and unusual files no longer crash Leanify or come out broken: every
  format validates its structure before it changes anything, decompression is limited per input file (zip bombs),
  and files that cannot be changed safely are left as they are (signed executables, JPEG with multi-picture data,
  XML with DTD entities, …).
* **New formats:** [WebP](#webp-image-webp) images, [PDF](#pdf-document-pdf) documents, [JSON](#json-document-json),
  [WOFF](#woff-font-woff) fonts and [Apple icons](#apple-icon-image-icns).
* **New options:** `-o` to write to another file, `--keep-mtime`, `--ext-include` / `--ext-exclude`, keeping XMP,
  IPTC or any PNG chunk, lossy JSON numbers, and a library cache (`-l`).
* **Fixed long-standing bugs**, several of them reported upstream: garbled animated PNGs, broken UPX executables, fast mode
  emptying JPEG files, and more (see the [changelog](CHANGELOG.md)).
* **Paths:** wildcard patterns, non-ASCII names on Windows, files given twice processed once, a non-zero exit code
  when a file cannot be read or written.
* **Builds:** C++20, Windows and Linux on ARM64, macOS 11+ binaries. Every change is tested on Linux, macOS and
  Windows with gcc, clang and MSVC, under AddressSanitizer, and against golden output files.


## Disclaimer

Leanify is provided as is, without warranty of any kind. I'm not responsible for any consequence of using it.

**PLEASE BACK UP YOUR FILES BEFORE USING LEANIFY!**


## File Formats


#### APK file (.apk)

It is based on [ZIP].

Note that modifying files inside `APK` will break digital signature.
To install it, you'll have to sign it again.

If you don't want to modify any files inside `APK`, use `-d 1` option.


#### Comic book archive (.cbt, .cbz)

`cbt` is based on [tar]. `cbz` is based on [ZIP].


#### Microsoft Office document 2007-2013 (.docx, .xlsx, .pptx)

It is based on [XML] and [ZIP].

Office document 1997-2003 (.doc, .xls, .ppt) is not supported.


#### Data URI (.html .htm .js .css)

Looks for `data:image/*;base64` and `data:font/woff;base64` (also `application/font-woff`, `application/x-font-woff`) and
leanify the base64 encoded embedded images and fonts.


#### Design Web Format (.dwf, dwfx)

It is based on [ZIP].


#### EPUB file (.epub)

It is based on [ZIP].


#### FictionBook (.fb2, .fb2.zip)

It is based on [XML].

Leanify embedded images.


#### GFT file (.gft)

It's an image container format found in Tencent QQ.

Leanify the image inside.


#### gzip file (.gz, .tgz)

Leanify file inside and recompress deflate stream.

Remove all optional section: `FEXTRA`, `FNAME`, `FCOMMENT`, `FHCRC`.


#### JSON document (.json)

Remove all comments (JSONC-style `//` and `/* */`), unnecessary whitespace.

Key order, duplicate keys and integers are kept exactly as written.

Respell non-integer numbers in their shortest form with exactly the same decimal value
(`42.0` → `42`, `2.50` → `2.5`, `6.022e+023` → `6022e20`, `0.00001` → `1e-5`, `-0.0` → `-0`).

Files that are not valid JSON (or contain numbers out of double range) are left untouched.

With `--json-lossy <tolerance>`, additionally shorten near-integer and repeating-decimal
floats within the given relative tolerance (`4.9999999999999` → `5`, `3.2333333333` → `3.233333` at `1e-6`).


#### Apple Icon Image (.icns)

Leanify PNG images inside (and nested `.icns` data); JPEG 2000 and legacy bitmap entries are copied unchanged. The
`TOC ` element is updated to the new sizes.


#### Icon file (.ico)

Convert 256x256 BMP to [PNG].

Leanify [PNG] inside, if any.


#### Java archive (.jar)

It is based on [ZIP].


#### JPEG image (.jpeg, .jpg, .jpe, .jif, .jfif, .jfi, .thm)

Remove all application markers (e.g. `Exif`, `ICC profile`, `XMP`, `IPTC`) and comments. Keep them with
`--keep-exif` (all APP1 segments, which includes XMP), `--keep-icc`, `--keep-xmp`, `--keep-iptc`, or `--jpeg-keep-all`
for every marker and comment.

Optimize with `mozjpeg`.

Files with multi-picture data (`MPF`: MPO, Ultra HDR), data after the end of the image (e.g. motion photos), or
damaged data (truncated or corrupt) are left untouched.

**Lossy mode** (`--jpeg-lossy <score>`, off by default): the image is decoded and re-encoded with
[jpegli](https://github.com/google/jpegli) at the lowest quality whose [SSIMULACRA 2](https://github.com/cloudinary/ssimulacra2)
score against the input, as decoded, still reaches `<score>`, when that is smaller than the lossless result. 90 is
visually lossless, 70 high quality. The chroma subsampling of the input is kept, and metadata follows the same rules
as above. Grayscale and color (YCbCr) images are re-encoded; CMYK, YCCK and RGB JPEGs, images smaller than 8×8, and the
files left untouched above stay lossless, and fast mode (`-f`) does not re-encode. The final file is decoded and scored again before it is used. The output is
the same on every platform (jpegli is built without run-time CPU dispatch). **The score is taken against the input,
not the original photo: every run of Leanify with `--jpeg-lossy` may lose quality again**, so use it once, on the
originals. Embedded JPEGs in other files (PDF) stay lossless.


#### Lua object file (.lua, .luac)

Remove all debugging information:

* Source name
* Line defined and last line defined
* Source line position list
* Local list
* Upvalue list


#### OpenDocument (.odt, .ods, .odp, .odb, .odg, .odf)

It is based on [XML] and [ZIP].


#### OpenRaster (.ora)

It is based on OpenDocument and [PNG].


#### PE file (.exe, .dll, .ocx, .scr, .cpl)

Leanify embedded resource.

Remove `Relocation Table` in executable file, unless it supports ASLR (`DYNAMIC_BASE`).

Remove undocumented `Rich Header`.

Overlap `PE Header` and `DOS Header`, unless the header area holds other data (packers such as UPX, bound imports):
then the headers stay as they are.

Signed files (Authenticode), files with data appended after the last section (installers, self-extracting archives)
and malformed files are left untouched.


#### PDF document (.pdf)

The file is rewritten as a single revision: old revisions of incrementally updated files, unreferenced objects and
padding are dropped. Files that declare PDF 1.5 or later get their small objects packed into compressed object
streams and a compressed cross-reference stream; older files (and PDF/A-1, which forbids them) keep a plain
cross-reference table.

Streams: `FlateDecode` data is recompressed with Zopfli, and streams without a filter are compressed when that is
smaller (except XMP metadata, which stays readable). Images compressed with `FlateDecode` get the PNG predictor that
compresses best. Embedded JPEG images (`DCTDecode`) are optimized losslessly like [JPEG] files, but every marker
segment (metadata, ICC profile, the Adobe color transform) is kept. `LZWDecode` streams become `FlateDecode`, and
`ASCIIHexDecode` and `ASCII85Decode` layers are removed. Identical images are stored once.

Embedded files (attachments) are optimized like files of their own format (an attached PNG, ZIP, JSON, ...), and
their `/Params /Size` and MD5 `/CheckSum` are updated to match; `--pdf-keep-embedded-files` leaves their content as it
is (it is still recompressed).

Numbers, strings, metadata (`/Info`, XMP), fonts and image pixels are kept exactly as they were, and so are object
numbers except in linearized files. The result is read back and compared with the original before it is written:
every object by value, every stream by its decoded data, JPEG images by their DCT coefficients.

Linearized ("fast web view") files stay linearized: they are written again in page order with a new hint stream
(ISO 32000-1 Annex F, checked against the file before it is written), renumbering the objects as linearization
requires. `--pdf-linearize never` writes them without linearization, which is smaller; `--pdf-linearize always`
linearizes every file. A linearized file whose pages inherit attributes from the page tree is left untouched, unless
`--pdf-linearize never` is given (with `always`, such a file that wasn't linearized is written without it).

Encrypted and digitally signed files, files with data after the final `%%EOF` and files whose structure is damaged
(cross-reference offsets that don't match, wrong stream lengths) are left untouched.


#### PNG image (.png, .apng)

Remove all ancillary chunks except for:

* `tRNS`: transparent information
* `fdAT`, `fcTL`, `acTL`: These chunks are used by `APNG`
* `npTc`: Android 9Patch images (*.9.png)
* `iCCP` with `--keep-icc`, `eXIf` with `--keep-exif`, the XMP `iTXt` chunk with `--keep-xmp`
* any chunk listed with `--png-keep`, e.g. `--png-keep pHYs` to keep the physical pixel size (DPI)

Optimize with `ZopfliPNG`.

In animated PNGs only the default image is recompressed, and its colour type, bit depth and palette are kept, because
the other frames are stored in them.

The RGB values of fully transparent pixels are kept, because they matter for textures that are filtered, mipmapped or
premultiplied. With `--lossy-transparent` they may be changed to compress better, which is invisible otherwise.


#### RDB archive (.rdb)

It is an archive format found in Tencent QQ.

Leanify all files inside.


#### Flash file (.swf)

Leanify embedded images.

Recompress it with `LZMA`.

Remove Metadata Tag.


#### SVG image (.svg, .svgz)

It is based on [XML].

Remove metadata.

Shrink spaces in attributes.

Remove empty attributes.

Remove empty text element and container element.

The XML declaration is removed when the file needs none (UTF-8, or UTF-16 with its byte order mark). Files in other
encodings keep their declaration, and UTF-16/UTF-32 files keep their byte order mark. `--svg-force-utf8` converts
UTF-16, UTF-32 and ISO-8859-1 files to UTF-8 (about half the size for UTF-16); `--svg-skip-non-utf8` leaves every
file that is not in UTF-8 unchanged.

#### tar archive (.tar)

Leanify all files inside.


#### WebP image (.webp)

Lossless: every pixel stays exactly the same, including the hidden colors of fully transparent pixels. With
`--lossy-transparent`, those colors may change in lossless images (`VP8L`), which often saves a lot.

Re-encode lossless images (`VP8L`), also the frames of animations, at maximum effort with
[libwebp](https://chromium.googlesource.com/webm/libwebp).

Re-encode the alpha plane of lossy images (`ALPH`) losslessly, trying every prediction filter; drop it when the image
is fully opaque. Lossy image data (`VP8`) is never re-encoded.

Remove `EXIF`, `XMP` and ICC profiles unless kept with `--keep-exif`, `--keep-xmp` or `--keep-icc`, and unknown chunks.
A still image that no longer needs the extended format (`VP8X`) is written in the simple one.

Every re-encoded image is decoded and compared with the original before it is used. Fast mode (`-f`) only removes
metadata.

**Lossy mode** (`--webp-lossy <score>`, off by default): lossless still images (`VP8L`) may be re-encoded as lossy
(`VP8`) at the lowest quality whose [SSIMULACRA 2](https://github.com/cloudinary/ssimulacra2) score still reaches
`<score>`, when that is smaller than the lossless result. 90 is visually lossless, 70 high quality. The alpha plane
stays lossless; for images with transparency the score is the worse of the two over a dark and a bright background,
as libjxl's `ssimulacra2` tool computes it, and the hidden colors of fully transparent pixels may change. Images that
are already lossy are never re-encoded, so running Leanify again loses nothing more. Animations and images smaller
than 8×8 stay lossless. The final file is decoded and scored again before it is used. Leanify's own port of the
metric gives the same score on every platform.


#### WOFF font (.woff)

Recompress every font table and the extended metadata with `Zopfli`; uncompressed tables are compressed when that
makes them smaller. Private data is kept as is.


#### XML document (.xml, .xsl, .xslt)

Remove all comments, unnecessary spaces, tabs, line breaks.


#### XPInstall (.xpi)

It is based on [ZIP].

Note that modifying files inside `xpi` will break digital signature.
To install it, you'll have to sign it again.


#### XPS document (.xps, .oxps)

It is based on [XML] and [ZIP].


#### ZIP archive (.zip)

Leanify all files inside and recompress deflate stream using [Zopfli](https://github.com/google/zopfli).

Use `STORE` method if `DEFLATE` makes file larger.

Remove extra field in `Local file header`.

Remove `Data descriptor structure`, write those information to `Local file header`.

Remove extra field and file comment in `Central directory file header`.

Remove comment in `End of central directory record`.



## Usage

```
Usage: leanify [options] paths
  -i, --iteration <iteration>   More iterations produce better result, but
                                  use more time, default is 15.
  -d, --max_depth <max depth>   Maximum recursive depth, default is 32.
                                  Set to 1 will disable recursive minifying.
  -f, --fastmode                Fast mode, no recompression.
  -q, --quiet                   No output to stdout.
  -v, --verbose                 Verbose output.
  -p, --parallel                Distribute all tasks to all CPUs.
  -o, --output <file>           Write the result to this file and leave the
                                  input unchanged. Only with exactly one
                                  input file.
  --keep-mtime                  Keep the modification time of changed files.
  --ext-include <list>          Only process files with these extensions
                                  (comma-separated, e.g. png,jpg). Files
                                  inside archives are not filtered.
  --ext-exclude <list>          Skip files with these extensions
                                  (comma-separated, e.g. xml,jar).
  --keep-exif                   Do not remove Exif (JPEG APP1, PNG eXIf, WebP
                                  EXIF).
  --keep-icc                    Do not remove ICC profile.
  --keep-xmp                    Do not remove XMP metadata (JPEG, PNG, WebP).
  --keep-iptc                   Do not remove IPTC metadata (JPEG APP13).
  --lossy-transparent           Allow changing the hidden colors of fully
                                  transparent pixels (PNG, WebP lossless).
                                  Invisible, but it matters for textures
                                  that are filtered or premultiplied.
  --jpeg-keep-all               Do not remove any metadata or comments in JPEG.
  --jpeg-arithmetic             Use arithmetic coding for JPEG.
  --jpeg-lossy <score>          Re-encode JPEG images with jpegli when that is
                                  smaller and keeps this SSIMULACRA2 score
                                  (0-100) against the input: 90 is visually
                                  lossless, 70 high quality. Each run loses
                                  quality again. Default: 0 (off).
  --png-lossless-transparent    Keep the hidden colors of fully transparent
                                  pixels. This is now the default; kept for
                                  old command lines.
  --png-keep <list>             Do not remove these PNG chunks
                                  (comma-separated, e.g. pHYs,tEXt).
  --webp-lossy <score>          Re-encode lossless WebP still images as lossy
                                  when that is smaller and keeps this
                                  SSIMULACRA2 score (0-100): 90 is visually
                                  lossless, 70 high quality. Alpha stays
                                  lossless. Default: 0 (off).
  --zip-deflate                 Try deflate even if not compressed originally.
  --pdf-linearize <keep|never|always>
                                PDF linearization (fast web view): keep (default)
                                  keeps linearized files linearized, never writes
                                  every file without it (smaller), always
                                  linearizes every file.
  --pdf-keep-embedded-files     Do not optimize files embedded in PDFs
                                  (attachments).
  --svg-force-utf8              Convert SVG files in UTF-16, UTF-32 or
                                  ISO-8859-1 to UTF-8 (smaller). By default
                                  they keep their encoding.
  --svg-skip-non-utf8           Leave SVG files that are not in UTF-8 unchanged.
  --json-lossy <tolerance>      Enable lossy JSON number optimisation with given
                                  relative tolerance. Numbers are shortened when
                                  the relative error is within the tolerance.
                                  Example: 4.9999999999999->5 (with 1e-6).
                                  Default: 0 (lossless). Suggested value: 1e-6.
  -l, --library <path>          Use library to store and reuse already
                                  compressed files. Set * for a temp folder.
```

Each path can be a file, a directory (processed recursively; symlinks and junctions inside it are not followed) or,
if no such path exists, a wildcard pattern. This matters on Windows, where `cmd` does not expand wildcards, and for
quoted patterns everywhere:

```
leanify "photos\*.jpg"          # * and ? match within one name
leanify "site/**/*.png"         # ** matches any number of directories
leanify "icons/[a-f]*.ico"      # character classes, [!...] negates
```

Matching is case-insensitive on Windows. On Linux and macOS, as in a shell, wildcards do not match names starting
with a dot unless the pattern does. A file named by several arguments, or reachable through several hard links, is
processed once.

To leave some file types alone, filter by extension: `leanify --ext-exclude xml,jar dir` processes everything under
`dir` except XML and JAR files, and `leanify --ext-include png,jpg dir` only PNG and JPEG files. Only the last
extension counts (`gz` for `a.tar.gz`), case does not matter, and files inside archives are not filtered.


## Compiling

#### Windows

* Visual Studio 2019 16.11+ (C++20)

  Use Leanify.vcxproj (Win32, x64 and ARM64). With Visual Studio 2022, build with `/p:PlatformToolset=v143`.

* gcc 11+ or clang 12+ (MSYS2; on Windows on ARM64 use the CLANGARM64 environment)

  `build_gcc.bat` or `make` (`make CC=clang CXX=clang++` for clang)

All Windows builds link the C/C++ runtime statically: `leanify.exe` needs no DLLs beyond the system's.


#### Linux, Mac

  gcc 11+, clang 12+ or Apple Clang 13+ (C++20)
```
make
```

To run the tests (golden files, the same script CI runs): `bash tests/run_tests.sh ./leanify`.


## Changelog

See [CHANGELOG.md](CHANGELOG.md).


## Credits

Leanify was created by [JayXon](https://github.com/JayXon/Leanify). It is built on
[Zopfli and ZopfliPNG](https://github.com/google/zopfli), [LodePNG](https://github.com/lvandeve/lodepng),
[mozjpeg](https://github.com/mozilla/mozjpeg), [libwebp](https://chromium.googlesource.com/webm/libwebp), [LZMA SDK](https://www.7-zip.org/sdk.html),
[pugixml](https://pugixml.org/), [nlohmann/json](https://github.com/nlohmann/json),
[CLI11](https://github.com/CLIUtils/CLI11) and [Taskflow](https://github.com/taskflow/taskflow). The SSIMULACRA 2
metric is ported from [libjxl](https://github.com/libjxl/libjxl) (BSD-3-Clause). Lossy JPEG uses
[jpegli](https://github.com/google/jpegli) (BSD-3-Clause, commit `c7d342c`) with
[Highway](https://github.com/google/highway) 1.3.0 (Apache-2.0 or BSD-3-Clause).



[APK]: #apk-file-apk
[JPEG]: #jpeg-image-jpeg-jpg-jpe-jif-jfif-jfi-thm
[JSON]: #json-document-json
[PNG]: #png-image-png-apng
[tar]: #tar-archive-tar
[XML]: #xml-document-xml-xsl-xslt
[ZIP]: #zip-archive-zip
