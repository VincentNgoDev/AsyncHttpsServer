# Core regression and integration tests

Run from this directory's parent library root.

- Windows: `powershell -NoProfile -ExecutionPolicy Bypass -File tests/run_host_tests.ps1`
- Linux/macOS: `bash tests/run_host_tests.sh`
- Target HTTPS/JSON/static/SSE/ACK smoke (after an operator has prepared and explicitly uploaded the example filesystem): see `tests/integration/README.md`.

Prerequisites: a C++ compiler with C++11/C++17 support and Python 3. The scripts accept `CXX`, `CXXFLAGS`, `CXXSTD`, and `PYTHON` environment overrides. Set `CXXFLAGS=-fsanitize=address,undefined -fno-omit-frame-pointer` to run applicable host suites with sanitizers. Build outputs go under the system temporary directory; no board is opened or modified.

The host stubs exercise selected deterministic library paths; they do not emulate ESP-IDF TLS, Wi-Fi, FreeRTOS scheduling, filesystem timing, or physical hardware. Hardware qualification is separate and never runs implicitly from these scripts.
