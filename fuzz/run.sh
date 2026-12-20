#!/usr/bin/env bash
# Replays tests/input through every fuzz target, then fuzzes the given targets in parallel for SECONDS (fuzz/README.md).
# Usage: fuzz/run.sh [SECONDS] [TARGET...]   (defaults: 60 seconds; pdf webp zip png jpeg gz leanify)
# Build the targets first: make fuzz CC=clang CXX=clang++
# Crash inputs are written to fuzz/artifacts/; the corpus grows in fuzz/corpus/<target>/.
set -u
cd "$(dirname "$0")/.."

seconds=${1:-60}
shift || true
targets=("$@")
[ ${#targets[@]} -eq 0 ] && targets=(pdf webp zip png jpeg gz leanify)

build=fuzz/build/libfuzzer
exe=""
case "$(uname -s)" in
  MINGW* | MSYS* | CYGWIN*)
    exe=.exe
    # clang for Windows links the ASan runtime as a DLL next to its own libraries.
    asan_dll=$(clang++ -print-file-name=lib/windows/clang_rt.asan_dynamic-x86_64.dll)
    PATH="$(cygpath -u "$(dirname "$asan_dll")"):$PATH"
    # libFuzzer's own code is built without the MSVC STL's vector annotations, which makes ASan report
    # container-overflow inside libFuzzer (reading a corpus directory). Every other check stays on.
    windows_asan=:detect_container_overflow=0
    ;;
esac

# Leaks are out of scope, as in the AddressSanitizer CI job.
export ASAN_OPTIONS=${ASAN_OPTIONS:-detect_leaks=0${windows_asan:-}}
if ! compgen -G "$build/fuzz_*$exe" > /dev/null; then
  echo "No fuzz targets in $build: build them first (make fuzz CC=clang CXX=clang++)."
  exit 1
fi
mkdir -p fuzz/artifacts
failed=0

for binary in "$build"/fuzz_*"$exe"; do
  name=$(basename "$binary" "$exe")
  if ! "$binary" -runs=0 -artifact_prefix="fuzz/artifacts/$name-" tests/input > "fuzz/artifacts/$name.log" 2>&1; then
    echo "FAIL: $name on tests/input (fuzz/artifacts/$name.log)"
    failed=1
  fi
done
[ $failed -eq 0 ] && echo "tests/input: no failures in any target"

# One fuzzing session per target, all at once.
fuzz_one() {
  local target=$1 corpus=fuzz/corpus/$1 dict=() timeout=60
  mkdir -p "$corpus"
  [ -f "fuzz/$target.dict" ] && dict=(-dict="fuzz/$target.dict")
  # The lossy WebP and JPEG quality searches encode and score an image many times: a small image that takes 2 s in a
  # release build takes over a minute under ASan + UBSan. Slow, not hung: those targets get more time per input.
  case $target in webp|jpeg|leanify) timeout=180 ;; esac
  "$build/fuzz_$target$exe" "$corpus" tests/input "${dict[@]}" -max_len=65536 -timeout=$timeout -rss_limit_mb=4096 \
    -max_total_time="$seconds" -print_final_stats=1 -artifact_prefix="fuzz/artifacts/$target-" \
    > "fuzz/artifacts/$target.log" 2>&1
}
pids=()
for target in "${targets[@]}"; do
  fuzz_one "$target" &
  pids+=($!)
done
for i in "${!targets[@]}"; do
  target=${targets[$i]}
  if wait "${pids[$i]}"; then
    runs=$(grep -E '^stat::number_of_executed_units' "fuzz/artifacts/$target.log" | awk '{print $2}')
    echo "$target: $runs runs, no failures"
  else
    echo "FAIL: $target (fuzz/artifacts/$target.log)"
    grep -m3 -E 'runtime error|ERROR:|^fuzz_' "fuzz/artifacts/$target.log"
    failed=1
  fi
done
exit $failed
