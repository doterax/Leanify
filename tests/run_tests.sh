#!/usr/bin/env bash
#
# Portable test script for Leanify.
# Works on Linux, macOS, and Windows (MSYS2/Git Bash).
#
# Usage: ./tests/run_tests.sh [path/to/leanify]
#
# Tests:
#   1. Determinism: leanify produces identical output on two independent runs
#   2. Correctness: output matches the pre-computed expected results in tests/output
#   3. Lossy modes: tests/output_lossy after --json-lossy 1e-6, tests/output_lossy_transparent after
#      --lossy-transparent, tests/output_webp_lossy after --webp-lossy 90
#   4. Fast mode sanity: -f never empties, grows or truncates a file
#   5. Options: -o, --keep-mtime, --ext-include/--ext-exclude, metadata --keep-* / --png-keep
#
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
INPUT_DIR="$SCRIPT_DIR/input"
EXPECTED_DIR="$SCRIPT_DIR/output"

# Convert Unix paths to native when calling Windows binaries
to_native() {
    if command -v cygpath >/dev/null 2>&1; then
        cygpath -m "$1"
    elif command -v wslpath >/dev/null 2>&1; then
        wslpath -m "$1"
    else
        local p="$1"
        # Docker Desktop WSL: /mnt/host/d/... → D:/...
        if [[ "$p" =~ ^/mnt/host/([a-zA-Z])(/.*) ]]; then
            echo "${BASH_REMATCH[1]^^}:${BASH_REMATCH[2]}"
        # Standard WSL: /mnt/d/... → D:/...
        elif [[ "$p" =~ ^/mnt/([a-zA-Z])(/.*) ]]; then
            echo "${BASH_REMATCH[1]^^}:${BASH_REMATCH[2]}"
        else
            echo "$p"
        fi
    fi
}

# Portable binary file comparison (cmp may not exist in minimal MSYS2)
files_equal() {
    if command -v cmp >/dev/null 2>&1; then
        cmp -s "$1" "$2"
    elif command -v diff >/dev/null 2>&1; then
        diff -q "$1" "$2" >/dev/null 2>&1
    else
        # Fallback: compare checksums
        local h1 h2
        if command -v sha256sum >/dev/null 2>&1; then
            h1=$(sha256sum < "$1" | cut -d' ' -f1)
            h2=$(sha256sum < "$2" | cut -d' ' -f1)
        elif command -v md5sum >/dev/null 2>&1; then
            h1=$(md5sum < "$1" | cut -d' ' -f1)
            h2=$(md5sum < "$2" | cut -d' ' -f1)
        elif command -v shasum >/dev/null 2>&1; then
            h1=$(shasum < "$1" | cut -d' ' -f1)
            h2=$(shasum < "$2" | cut -d' ' -f1)
        else
            echo "ERROR: No file comparison tool found (cmp, diff, sha256sum, md5sum, shasum)" >&2
            exit 1
        fi
        [ "$h1" = "$h2" ]
    fi
}

# Resolve leanify binary
if [ $# -ge 1 ]; then
    LEANIFY="$1"
else
    # Auto-detect
    if [ -f "$REPO_DIR/leanify.exe" ]; then
        LEANIFY="$REPO_DIR/leanify.exe"
    elif [ -f "$REPO_DIR/leanify" ]; then
        LEANIFY="$REPO_DIR/leanify"
    else
        echo "ERROR: leanify binary not found. Pass path as argument or build first." >&2
        exit 1
    fi
fi

echo "=== Leanify Test Suite ==="
echo "Binary:   $LEANIFY"
echo "Input:    $INPUT_DIR"
echo "Expected: $EXPECTED_DIR"
echo ""

# Validate directories
if [ ! -d "$INPUT_DIR" ]; then
    echo "ERROR: Input directory not found: $INPUT_DIR" >&2
    exit 1
fi
if [ ! -d "$EXPECTED_DIR" ]; then
    echo "ERROR: Expected output directory not found: $EXPECTED_DIR" >&2
    exit 1
fi

# Count input files dynamically
FILE_COUNT=$(find "$INPUT_DIR" -maxdepth 1 -type f | wc -l | tr -d ' ')
if [ "$FILE_COUNT" -eq 0 ]; then
    echo "ERROR: No test files found in $INPUT_DIR" >&2
    exit 1
fi
echo "Found $FILE_COUNT test file(s)"
echo ""

# Create temp working directories under repo (avoids Unix/Windows path issues)
TEMP_BASE="$REPO_DIR/.test_tmp_$$"
TEMP1="$TEMP_BASE/temp1"
TEMP2="$TEMP_BASE/temp2"
LIB_TEMP1="$TEMP_BASE/lib1"
LIB_TEMP2="$TEMP_BASE/lib2"

cleanup() {
    rm -rf "$TEMP_BASE"
}
trap cleanup EXIT

mkdir -p "$TEMP1" "$TEMP2" "$LIB_TEMP1" "$LIB_TEMP2"

# Copy input to both temp directories
cp -r "$INPUT_DIR"/. "$TEMP1"/
cp -r "$INPUT_DIR"/. "$TEMP2"/

FAILED=0

# --- Test 1: Run leanify on temp1 ---
echo "--- Run 1: leanify -p -l $LIB_TEMP1 $TEMP1 ---"
"$LEANIFY" -p -l "$(to_native "$LIB_TEMP1")" "$(to_native "$TEMP1")"
echo ""

# --- Test 2: Run leanify on temp2 ---
echo "--- Run 2: leanify -p -l $LIB_TEMP2 $TEMP2 ---"
"$LEANIFY" -p -l "$(to_native "$LIB_TEMP2")" "$(to_native "$TEMP2")"
echo ""

# --- Compare temp1 vs temp2 (determinism) ---
echo "=== Test: Determinism (temp1 == temp2) ==="
DETERMINISM_OK=true
for f in "$TEMP1"/*; do
    fname="$(basename "$f")"
    if [ ! -f "$TEMP2/$fname" ]; then
        echo "  FAIL: $fname missing in temp2"
        DETERMINISM_OK=false
        continue
    fi
    if files_equal "$f" "$TEMP2/$fname"; then
        echo "  OK:   $fname"
    else
        echo "  FAIL: $fname differs between runs"
        DETERMINISM_OK=false
    fi
done
# Check for extra files in temp2
for f in "$TEMP2"/*; do
    fname="$(basename "$f")"
    if [ ! -f "$TEMP1/$fname" ]; then
        echo "  FAIL: $fname exists in temp2 but not temp1"
        DETERMINISM_OK=false
    fi
done

if $DETERMINISM_OK; then
    echo "PASSED: Determinism test"
else
    echo "FAILED: Determinism test"
    FAILED=1
fi
echo ""

# --- Compare temp1 vs expected output (correctness) ---
echo "=== Test: Correctness (temp1 == expected) ==="
CORRECTNESS_OK=true
for f in "$EXPECTED_DIR"/*; do
    [ -f "$f" ] || continue
    fname="$(basename "$f")"
    if [ ! -f "$TEMP1/$fname" ]; then
        echo "  FAIL: $fname missing in temp1 output"
        CORRECTNESS_OK=false
        continue
    fi
    if files_equal "$f" "$TEMP1/$fname"; then
        echo "  OK:   $fname"
    else
        EXPECTED_SIZE=$(wc -c < "$f" | tr -d ' ')
        ACTUAL_SIZE=$(wc -c < "$TEMP1/$fname" | tr -d ' ')
        echo "  FAIL: $fname size mismatch (expected=$EXPECTED_SIZE, actual=$ACTUAL_SIZE)"
        CORRECTNESS_OK=false
    fi
done
# Check for files in temp1 not in expected (new input files without expected output)
for f in "$TEMP1"/*; do
    fname="$(basename "$f")"
    if [ ! -f "$EXPECTED_DIR/$fname" ]; then
        echo "  WARN: $fname in output but no expected file (add to tests/output?)"
    fi
done

if $CORRECTNESS_OK; then
    echo "PASSED: Correctness test"
else
    echo "FAILED: Correctness test"
    FAILED=1
fi
echo ""

# --- Test 3: Lossy modes ---
# Each file in the directory must match its tests/input counterpart after leanify with the given options.
lossy_test() {  # lossy_test <expected dir> <name> <options...>
    local LOSSY_EXPECTED_DIR="$1" name="$2"; shift 2
    [ -d "$LOSSY_EXPECTED_DIR" ] || return 0
    echo "=== Test: $name ($*) ==="
    local LOSSY_TEMP="$TEMP_BASE/lossy_$(basename "$LOSSY_EXPECTED_DIR")"
    mkdir -p "$LOSSY_TEMP"

    local LOSSY_OK=true f fname src
    for f in "$LOSSY_EXPECTED_DIR"/*; do
        [ -f "$f" ] || continue
        fname="$(basename "$f")"
        src="$INPUT_DIR/$fname"
        if [ ! -f "$src" ]; then
            echo "  SKIP: $fname (no matching input file)"
            continue
        fi
        cp "$src" "$LOSSY_TEMP/$fname"
        "$LEANIFY" "$@" "$(to_native "$LOSSY_TEMP/$fname")" >/dev/null 2>&1
        if files_equal "$f" "$LOSSY_TEMP/$fname"; then
            echo "  OK:   $fname"
        else
            EXPECTED_SIZE=$(wc -c < "$f" | tr -d ' ')
            ACTUAL_SIZE=$(wc -c < "$LOSSY_TEMP/$fname" | tr -d ' ')
            echo "  FAIL: $fname size mismatch (expected=$EXPECTED_SIZE, actual=$ACTUAL_SIZE)"
            LOSSY_OK=false
        fi
    done

    if $LOSSY_OK; then
        echo "PASSED: $name test"
    else
        echo "FAILED: $name test"
        FAILED=1
    fi
    echo ""
}
lossy_test "$SCRIPT_DIR/output_lossy" "JSON lossy mode" --json-lossy 1e-6
lossy_test "$SCRIPT_DIR/output_lossy_transparent" "Lossy transparent mode" --lossy-transparent
lossy_test "$SCRIPT_DIR/output_webp_lossy" "WebP lossy mode" --webp-lossy 90
lossy_test "$SCRIPT_DIR/output_jpeg_lossy" "JPEG lossy mode" --jpeg-lossy 90
lossy_test "$SCRIPT_DIR/output_jpeg_lossy_keep" "JPEG lossy mode with metadata" --jpeg-lossy 90 --keep-exif --keep-icc
lossy_test "$SCRIPT_DIR/output_svg_utf8" "SVG converted to UTF-8" --svg-force-utf8
lossy_test "$SCRIPT_DIR/output_svg_skip_non_utf8" "SVG not in UTF-8 left unchanged" --svg-skip-non-utf8

# --- Test 4: Fast mode sanity ---
# Fast mode takes other code paths (no recompression). Its output is not pinned by golden files, but it must never
# lose data: every non-empty input stays non-empty and never grows, and a JPEG keeps its first and last two bytes
# (SOI, and EOI or whatever trailing data the input ends with).
echo "=== Test: Fast mode sanity (-f) ==="
FAST_TEMP="$TEMP_BASE/fast"
mkdir -p "$FAST_TEMP"
cp -r "$INPUT_DIR"/. "$FAST_TEMP"/
"$LEANIFY" -f -q "$(to_native "$FAST_TEMP")" >/dev/null 2>&1 || true
FAST_OK=true
for f in "$INPUT_DIR"/*; do
    [ -f "$f" ] || continue
    fname="$(basename "$f")"
    in_size=$(wc -c < "$f" | tr -d ' ')
    out_size=$(wc -c < "$FAST_TEMP/$fname" | tr -d ' ')
    if [ "$in_size" -gt 0 ] && [ "$out_size" -eq 0 ]; then
        echo "  FAIL: $fname became empty"
        FAST_OK=false
    elif [ "$out_size" -gt "$in_size" ]; then
        echo "  FAIL: $fname grew ($in_size -> $out_size)"
        FAST_OK=false
    elif [[ "$fname" == *.jpg ]] && \
         { [ "$(head -c 2 "$FAST_TEMP/$fname" | od -An -tx1)" != "$(head -c 2 "$f" | od -An -tx1)" ] || \
           [ "$(tail -c 2 "$FAST_TEMP/$fname" | od -An -tx1)" != "$(tail -c 2 "$f" | od -An -tx1)" ]; }; then
        echo "  FAIL: $fname is no longer a complete JPEG"
        FAST_OK=false
    else
        echo "  OK:   $fname"
    fi
done
if $FAST_OK; then
    echo "PASSED: Fast mode sanity test"
else
    echo "FAILED: Fast mode sanity test"
    FAILED=1
fi
echo ""

# --- Test 5: Command-line options that change where and how results are written ---
echo "=== Test: Output options ==="
OPT_TEMP="$TEMP_BASE/options"
mkdir -p "$OPT_TEMP"
OPT_OK=true
opt_check() {  # opt_check <description> <condition...>
    local desc="$1"; shift
    if "$@"; then
        echo "  OK:   $desc"
    else
        echo "  FAIL: $desc"
        OPT_OK=false
    fi
}
SAMPLE=froggy.png

# -o writes the result to another file and leaves the input unchanged.
cp "$INPUT_DIR/$SAMPLE" "$OPT_TEMP/in.png"
"$LEANIFY" -q -o "$(to_native "$OPT_TEMP/out.png")" "$(to_native "$OPT_TEMP/in.png")" >/dev/null 2>&1 || true
opt_check "-o leaves the input unchanged" files_equal "$INPUT_DIR/$SAMPLE" "$OPT_TEMP/in.png"
opt_check "-o writes the leanified result" files_equal "$EXPECTED_DIR/$SAMPLE" "$OPT_TEMP/out.png"

# -o with more than one input file is refused before anything is written.
cp "$INPUT_DIR/$SAMPLE" "$OPT_TEMP/in2.png"
if "$LEANIFY" -q -o "$(to_native "$OPT_TEMP/out2.png")" "$(to_native "$OPT_TEMP/in.png")" \
       "$(to_native "$OPT_TEMP/in2.png")" >/dev/null 2>&1; then
    opt_check "-o with two inputs fails" false
else
    opt_check "-o with two inputs fails" true
fi
opt_check "-o with two inputs writes nothing" test ! -e "$OPT_TEMP/out2.png"
opt_check "-o with two inputs leaves the inputs unchanged" files_equal "$INPUT_DIR/$SAMPLE" "$OPT_TEMP/in2.png"

# --keep-mtime gives the rewritten file the modification time of the original.
cp "$INPUT_DIR/$SAMPLE" "$OPT_TEMP/mtime.png"
touch -t 202001020304.05 "$OPT_TEMP/mtime.png" "$OPT_TEMP/mtime.ref"
"$LEANIFY" -q --keep-mtime "$(to_native "$OPT_TEMP/mtime.png")" >/dev/null 2>&1 || true
opt_check "--keep-mtime rewrites the file" files_equal "$EXPECTED_DIR/$SAMPLE" "$OPT_TEMP/mtime.png"
opt_check "--keep-mtime keeps the modification time" \
    test ! "$OPT_TEMP/mtime.png" -nt "$OPT_TEMP/mtime.ref" -a ! "$OPT_TEMP/mtime.png" -ot "$OPT_TEMP/mtime.ref"

# --ext-include / --ext-exclude select files by extension (case-insensitive, leading dot optional).
JSON_SAMPLE=011828a47.json
mkdir -p "$OPT_TEMP/ext_in" "$OPT_TEMP/ext_ex"
cp "$INPUT_DIR/$SAMPLE" "$INPUT_DIR/$JSON_SAMPLE" "$OPT_TEMP/ext_in/"
cp "$INPUT_DIR/$SAMPLE" "$INPUT_DIR/$JSON_SAMPLE" "$OPT_TEMP/ext_ex/"
"$LEANIFY" -q --ext-include JSON "$(to_native "$OPT_TEMP/ext_in")" >/dev/null 2>&1 || true
opt_check "--ext-include processes matching files" files_equal "$EXPECTED_DIR/$JSON_SAMPLE" "$OPT_TEMP/ext_in/$JSON_SAMPLE"
opt_check "--ext-include skips other files" files_equal "$INPUT_DIR/$SAMPLE" "$OPT_TEMP/ext_in/$SAMPLE"
"$LEANIFY" -q --ext-exclude .png,txt "$(to_native "$OPT_TEMP/ext_ex")" >/dev/null 2>&1 || true
opt_check "--ext-exclude skips matching files" files_equal "$INPUT_DIR/$SAMPLE" "$OPT_TEMP/ext_ex/$SAMPLE"
opt_check "--ext-exclude processes other files" files_equal "$EXPECTED_DIR/$JSON_SAMPLE" "$OPT_TEMP/ext_ex/$JSON_SAMPLE"

# --png-lossless-transparent is still accepted (keeping the colors of transparent pixels is now the default).
TRANSPARENT_SAMPLE=png_transparent_noise.png
cp "$INPUT_DIR/$TRANSPARENT_SAMPLE" "$OPT_TEMP/$TRANSPARENT_SAMPLE"
"$LEANIFY" -q --png-lossless-transparent "$(to_native "$OPT_TEMP/$TRANSPARENT_SAMPLE")" >/dev/null 2>&1 || true
opt_check "--png-lossless-transparent gives the default result" \
    files_equal "$EXPECTED_DIR/$TRANSPARENT_SAMPLE" "$OPT_TEMP/$TRANSPARENT_SAMPLE"

# Metadata options keep exactly the selected metadata (the golden files above check that the default removes it all).
contains() { LC_ALL=C grep -aq "$2" "$1"; }
meta_check() {  # meta_check <options> <file> <strings that must remain> -- <strings that must go>
    local opts="$1" file="$2"; shift 2
    cp "$INPUT_DIR/$file" "$OPT_TEMP/$file"
    # shellcheck disable=SC2086
    "$LEANIFY" -q $opts "$(to_native "$OPT_TEMP/$file")" >/dev/null 2>&1 || true
    local keep=true ok=true
    for s in "$@"; do
        if [ "$s" = "--" ]; then keep=false; continue; fi
        if $keep; then contains "$OPT_TEMP/$file" "$s" || ok=false
        else ! contains "$OPT_TEMP/$file" "$s" || ok=false; fi
    done
    opt_check "$opts on $file" $ok
}
meta_check "--png-keep pHYs" png_metadata.png pHYs -- tEXt eXIf iTXt
meta_check "--png-keep tEXt,pHYs" png_metadata.png pHYs tEXt -- eXIf iTXt
meta_check "--keep-exif" png_metadata.png eXIf -- pHYs tEXt iTXt
meta_check "--keep-xmp" png_metadata.png "XML:com.adobe.xmp" -- "Title" pHYs eXIf
meta_check "--keep-exif" jpeg_metadata.jpg "Exif" -- "Photoshop" "a comment"
meta_check "--keep-xmp" jpeg_metadata.jpg "xap/1.0" -- "Exif" "Photoshop" "a comment"
meta_check "--keep-iptc" jpeg_metadata.jpg "Photoshop" -- "Exif" "xap/1.0" "a comment"
meta_check "--jpeg-keep-all" jpeg_metadata.jpg "Exif" "xap/1.0" "Photoshop" "a comment"
# The golden files cover the defaults: linearized PDFs stay linearized, embedded files are optimized.
meta_check "--pdf-linearize never" pdf_linearized.pdf "/Catalog" -- "/Linearized" "Hello, Leanify"
meta_check "--pdf-linearize always" pdf_uncompressed.pdf "/Linearized" "/Catalog"
meta_check "--pdf-keep-embedded-files" pdf_embedded.pdf '{ "a" : 1 ,' -- '{"a":1'

if $OPT_OK; then
    echo "PASSED: Output options test"
else
    echo "FAILED: Output options test"
    FAILED=1
fi
echo ""

# --- Summary ---
if [ "$FAILED" -eq 0 ]; then
    echo "=== ALL TESTS PASSED ==="
    exit 0
else
    echo "=== SOME TESTS FAILED ==="
    exit 1
fi
