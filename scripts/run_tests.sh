#!/usr/bin/env bash
# Build + all automated tests.
#   scripts/run_tests.sh            unit + integration (C++), server contract tests (Python)
#   scripts/run_tests.sh --sanitize also run the whole suite under ASan/UBSan and TSan
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${BUILD_DIR:-$ROOT/build}"
JOBS="$(nproc 2>/dev/null || echo 4)"

echo "== configure + build ($BUILD)"
cmake -S "$ROOT" -B "$BUILD" -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build "$BUILD" -j"$JOBS"

echo "== C++ unit tests"
ctest --test-dir "$BUILD" -L unit --output-on-failure -j"$JOBS"
echo "== C++ integration tests"
ctest --test-dir "$BUILD" -L integration --output-on-failure -j4

echo "== status server contract tests (Python)"
(cd "$ROOT/server" && python3 -m unittest -v test_status_server.py)

echo "== end-to-end smoke test (Python, real processes)"
python3 "$ROOT/scripts/smoke_test.py" --bin "$BUILD/src/gmsl_collector"

if command -v mosquitto > /dev/null; then
    echo "== real MQTT broker"
    bash "$ROOT/scripts/test_real_broker.sh" "$BUILD/src/gmsl_collector"
else
    echo "== real MQTT broker: skipped (mosquitto not installed)"
fi

if [[ "${1:-}" == "--sanitize" ]]; then
    echo "== AddressSanitizer + UBSan"
    cmake -S "$ROOT" -B "$BUILD-asan" -DCMAKE_BUILD_TYPE=RelWithDebInfo -DGMSL_ENABLE_SANITIZERS=ON >/dev/null
    cmake --build "$BUILD-asan" -j"$JOBS"
    ctest --test-dir "$BUILD-asan" --output-on-failure -j4
    echo "== ThreadSanitizer"
    # setarch -R: GCC 11 TSan aborts ("unexpected memory mapping") under the
    # 32-bit mmap ASLR of recent kernels. Also needed at build time because
    # gtest_discover_tests runs the test binaries. See docs/DEVLOG.md section 6.
    NO_ASLR=(setarch "$(uname -m)" -R)
    cmake -S "$ROOT" -B "$BUILD-tsan" -DCMAKE_BUILD_TYPE=RelWithDebInfo -DGMSL_ENABLE_TSAN=ON >/dev/null
    "${NO_ASLR[@]}" cmake --build "$BUILD-tsan" -j"$JOBS"
    TSAN_OPTIONS="halt_on_error=1" "${NO_ASLR[@]}" ctest --test-dir "$BUILD-tsan" --output-on-failure -j4
fi
echo "== all tests passed"
