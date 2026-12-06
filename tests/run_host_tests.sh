#!/usr/bin/env bash
set -euo pipefail
SCRIPT_DIR="$(cd -- "$(dirname -- "$0")" && pwd)"
ROOT="$(cd -- "$SCRIPT_DIR/.." && pwd)"
BUILD_DIR="${TMPDIR:-/tmp}/asynchttps-server-host-tests"
mkdir -p "$BUILD_DIR"
CXX="${CXX:-g++}"
PYTHON="${PYTHON:-python3}"
read -r -a EXTRA_CXXFLAGS <<< "${CXXFLAGS:-}"
CXXSTD="${CXXSTD:-c++11}"
run_test() {
  local name="$1" std="$2"; shift 2
  "$CXX" "${EXTRA_CXXFLAGS[@]}" "-std=$std" -Wall -Wextra -Werror -pthread "$@" -o "$BUILD_DIR/$name"
  "$BUILD_DIR/$name"
}
run_test test_request_lifecycle "$CXXSTD" -I "$ROOT/src" "$SCRIPT_DIR/test_request_lifecycle.cpp"
run_test test_request_streaming "$CXXSTD" -I "$ROOT/src" "$SCRIPT_DIR/test_request_streaming.cpp"
run_test test_sse_lifecycle "$CXXSTD" -I "$ROOT/src" "$SCRIPT_DIR/test_sse_lifecycle.cpp"
run_test test_sse_manager_lifecycle c++17 -DASYNC_HTTPS_TEST_HOOKS -DASYNC_HTTPS_ENABLE_DIAGNOSTICS -I "$SCRIPT_DIR/host_stubs" -I "$ROOT/src" "$SCRIPT_DIR/test_sse_manager_lifecycle.cpp" "$SCRIPT_DIR/host_stubs/stub_runtime.cpp" "$ROOT/src/AsyncHttpsSse.cpp" "$ROOT/src/ResponseWriter.cpp" "$ROOT/src/RequestView.cpp"
run_test test_request_address c++17 -I "$SCRIPT_DIR/host_stubs" -I "$ROOT/src" "$SCRIPT_DIR/test_request_address.cpp" "$SCRIPT_DIR/host_stubs/stub_runtime.cpp" "$ROOT/src/RequestView.cpp"
run_test test_request_address_ipv4_only c++17 -DLWIP_IPV6=0 -I "$SCRIPT_DIR/host_stubs" -I "$ROOT/src" "$SCRIPT_DIR/test_request_address.cpp" "$SCRIPT_DIR/host_stubs/stub_runtime.cpp" "$ROOT/src/RequestView.cpp"
run_test test_static_file_errors c++17 -I "$SCRIPT_DIR/host_stubs" -I "$ROOT/src" "$SCRIPT_DIR/test_static_file_errors.cpp" "$SCRIPT_DIR/host_stubs/stub_runtime.cpp" "$ROOT/src/AsyncHttpsStaticFile.cpp" "$ROOT/src/ResponseWriter.cpp" "$ROOT/src/RequestView.cpp"
"$PYTHON" "$SCRIPT_DIR/check_header_config_contract.py"
"$PYTHON" "$SCRIPT_DIR/check_memory_contract.py"
$PYTHON "$SCRIPT_DIR/check_diagnostics_memory_contract.py"
