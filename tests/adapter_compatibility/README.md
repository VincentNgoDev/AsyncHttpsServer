# Adapter v0.1.0 compatibility reproduction kit

This kit reproduces the qualified host compatibility check for AsyncHttpsServer v0.1.1, AsyncHttpsJsonAdapter v0.1.0, and ArduinoJson 7.4.3. It is included in the release-closeout QA ZIP with the exact dependency source snapshots and test-only host socket stubs.

## Run from the extracted QA package

Requirements: Windows PowerShell 5.1 or newer, Python 3, and GCC with C++17 support (`g++`). From `source/tests/adapter_compatibility` run:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\run_adapter_compatibility.ps1
```

The script builds into `%TEMP%\asynchttps-adapter-closeout-tests`, runs the Adapter host regression executable, and compiles six compatibility profiles. It does not access a board or write to either Git repository.

## Pinned sources

- Core: source snapshot in `source/`, version `0.1.1`, base commit `62e3d005d11b0eb723d5a88648acc64fa104b997` plus the included working-tree diff.
- Adapter: `dependencies/AsyncHttpsJsonAdapter-v0.1.0/`, version `0.1.0`, source commit `60d3721b7bc9ec81a02f48479ea62ea312f3bc14`.
- ArduinoJson: `dependencies/ArduinoJson-7.4.3/`, upstream tag [`v7.4.3`](https://github.com/bblanchon/ArduinoJson/tree/v7.4.3); `library.properties` must report `version=7.4.3`.
- Compiler flags: `-std=c++17 -Wall -Wextra -Werror -pthread -DASYNC_HTTPS_TEST_HOOKS`.

`socket_address_stubs.cpp` supplies only the host `getpeername`, `getsockname`, and `inet_ntop` shims required to link the current Core `RequestView.cpp`. It is test-only and is not included in production Core or Adapter sources. The stubs return failure because the Adapter regression suite does not exercise address lookup; address API behavior is covered separately by the Core host suite.

The six compile-only profiles verify Core-first/Core-last include order and standard/custom Adapter API surfaces. They are not hardware runtime tests.
