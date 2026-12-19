# Fuzzing

`fuzz_leanify.cpp` is a [libFuzzer](https://llvm.org/docs/LibFuzzer.html) target, built once per format:

| Target | What the input is given to |
|---|---|
| `fuzz_leanify` | format detection, as on the command line (also the only way into tar and XML) |
| `fuzz_pdf`, `fuzz_webp`, `fuzz_png`, `fuzz_jpeg`, `fuzz_zip`, `fuzz_gz`, `fuzz_pe`, `fuzz_lua`, `fuzz_ico`, `fuzz_icns`, `fuzz_woff`, `fuzz_dwf`, `fuzz_gft`, `fuzz_rdb`, `fuzz_swf` | that format: its magic bytes are put in front of inputs that lack them |
| `fuzz_json`, `fuzz_html`, `fuzz_vcf`, `fuzz_mime` | that format, through its file extension |

Besides the sanitizers (ASan and UBSan by default), every input is checked for:

- a result that is larger than the input;
- two runs that differ. The second run writes its result in place at an earlier position, as a file inside a
  container does, which tests the `Format` contract;
- a format whose own verification rejects its result (`ReportVerificationFailure`). PDF checks every rewrite and
  WebP every re-encoded image; such a rejection is a bug in the writer, even though the file is then left unchanged.

The options (fast mode, keeping the ICC profile or Exif, PDF linearization, lossy WebP, ...) are taken from a hash of the input, so an input
reproduces a failure on its own.

## Running

```sh
make fuzz CC=clang CXX=clang++   # builds fuzz/build/libfuzzer/fuzz_*
bash fuzz/run.sh 600             # replays tests/input through every target, then fuzzes
                                 # pdf webp zip png jpeg gz leanify for 10 minutes in parallel
bash fuzz/run.sh 3600 pdf        # one target for an hour
```

The corpus grows in `fuzz/corpus/<target>/`, and crash inputs and logs go to `fuzz/artifacts/` (both ignored by
git). Run a single input with `fuzz/build/libfuzzer/fuzz_zip <file>`. On Windows, `run.sh` puts clang's ASan
runtime DLL on `PATH`; do the same to run a target directly.

Without libFuzzer (gcc, MSVC), `make fuzz FUZZ_ENGINE=replay` links a driver that runs the same checks over files
and directories: `fuzz/build/replay/fuzz_zip tests/input`. Set `FUZZ_FLAGS` for other compilers or sanitizers.
For example, `FUZZ_FLAGS="-g -O1"` builds without sanitizers, which MinGW gcc lacks.

`run.sh` uses a libFuzzer dictionary `fuzz/<target>.dict` when there is one: `pdf.dict` has PDF tokens, `webp.dict`
the RIFF chunk names and VP8 / VP8L signatures.

## When a target fails

Minimize the input (`fuzz_<target> -minimize_crash=1 -runs=10000 <crash file>`), fix the bug, and add the input to
`tests/input` with its expected output, as for any bug fix.

Known gaps:

- `pe.cpp` reads headers through structs laid over the file, so UBSan's alignment check is off for that file alone
  until it reads with `bytes.h`.
- On Windows, `run.sh` turns off ASan's container-overflow check, which reports false alarms inside libFuzzer itself.
