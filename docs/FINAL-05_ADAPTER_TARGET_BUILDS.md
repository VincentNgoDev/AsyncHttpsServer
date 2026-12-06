# FINAL-05 — Adapter JSON target builds

**Result: PASS on both qualified targets.** This closes the remaining target compile gate for the AsyncHttpsServer v0.1.1 final release candidate. No firmware was uploaded.

## Source and toolchain identity

- Official sketch: `AsyncHttpsJsonAdapter-v0.1.0/examples/JsonRestApi/JsonRestApi.ino` from Adapter commit `60d3721b7bc9ec81a02f48479ea62ea312f3bc14`.
- Adapter: v0.1.0.
- ArduinoJson: v7.4.3.
- Arduino CLI: 1.3.1.
- Arduino-ESP32 platform: `esp32:esp32` v3.3.3.
- Core actually selected by Arduino CLI: `G:\Code\Development\AsyncHttpsServer`, reported as AsyncHttpsServer 0.1.1 in both verbose logs. It did not select an installed 0.1.0 library.
- The 14 files in the active Core `src/` tree plus `library.properties` byte-match the source snapshot in `AsyncHttpsServer_v0.1.1_RELEASE_CLOSEOUT_QA.zip`. Combined source identity SHA-256: `ad23ee4241ec7f261f28b68fd88ae73767e920a1d9764d302c9a179c2d4311a7`.
- Adapter and ArduinoJson source folders were extracted from that pinned closeout package to a unique temporary dependency path. Verbose logs confirm ArduinoJson 7.4.3 was selected despite a separate 7.4.2 library also being installed.

## Results

| Board | FQBN / profile | Exit | Program memory | Global/static RAM | Warnings / errors |
|---|---|---:|---:|---:|---|
| LOLIN S2 Mini, PSRAM enabled | `esp32:esp32:lolin_s2_mini`; AP-independent compile profile | 0 | 1,000,654 / 1,310,720 bytes (76%) | 61,940 / 327,680 bytes (18%); 265,740 bytes free | 49 warnings / 0 errors |
| ESP32-S3 N16R8, OPI PSRAM, 16 MB flash | `esp32:esp32:esp32s3:FlashSize=16M,PSRAM=opi` | 0 | 988,695 / 1,310,720 bytes (75%) | 43,880 / 327,680 bytes (13%); 283,800 bytes free | 44 warnings / 0 errors |

All warnings were from Arduino-ESP32 / ESP-IDF HAL or TinyUSB headers (missing-field initializers). No warnings originated in the Core, Adapter, ArduinoJson, or example source. The full compiler output is preserved in the FINAL-05 evidence entries of the release-closeout QA package.

## Commands

The commands below were run with `--warnings all --verbose`, the existing Arduino CLI configuration, and isolated temporary build paths:

```powershell
& 'C:\Program Files\Arduino IDE\resources\app\lib\backend\resources\arduino-cli.exe' --config-file 'C:\Users\minhh\.arduinoIDE\arduino-cli.yaml' compile --fqbn esp32:esp32:lolin_s2_mini --library 'G:\Code\Development\AsyncHttpsServer' --library 'C:\Users\minhh\AppData\Local\Temp\asynchttps-final05-deps-0d022fbb550c41fcb6ab2ee2bcc19d1b\AsyncHttpsJsonAdapter-v0.1.0' --library 'C:\Users\minhh\AppData\Local\Temp\asynchttps-final05-deps-0d022fbb550c41fcb6ab2ee2bcc19d1b\ArduinoJson-7.4.3' --build-path 'C:\Users\minhh\AppData\Local\Temp\asynchttps-final05-target-builds-a4709124e6f043b485104b22a074557d\build-s2' --warnings all --verbose 'C:\Users\minhh\AppData\Local\Temp\asynchttps-final05-deps-0d022fbb550c41fcb6ab2ee2bcc19d1b\AsyncHttpsJsonAdapter-v0.1.0\examples\JsonRestApi'
& 'C:\Program Files\Arduino IDE\resources\app\lib\backend\resources\arduino-cli.exe' --config-file 'C:\Users\minhh\.arduinoIDE\arduino-cli.yaml' compile --fqbn esp32:esp32:esp32s3:FlashSize=16M,PSRAM=opi --library 'G:\Code\Development\AsyncHttpsServer' --library 'C:\Users\minhh\AppData\Local\Temp\asynchttps-final05-deps-0d022fbb550c41fcb6ab2ee2bcc19d1b\AsyncHttpsJsonAdapter-v0.1.0' --library 'C:\Users\minhh\AppData\Local\Temp\asynchttps-final05-deps-0d022fbb550c41fcb6ab2ee2bcc19d1b\ArduinoJson-7.4.3' --build-path 'C:\Users\minhh\AppData\Local\Temp\asynchttps-final05-target-builds-a4709124e6f043b485104b22a074557d\build-s3' --warnings all --verbose 'C:\Users\minhh\AppData\Local\Temp\asynchttps-final05-deps-0d022fbb550c41fcb6ab2ee2bcc19d1b\AsyncHttpsJsonAdapter-v0.1.0\examples\JsonRestApi'
```

The executable path was `C:\Program Files\Arduino IDE\resources\app\lib\backend\resources\arduino-cli.exe`. Each verbose log records the resolved full dependency paths, FQBN, platform version, memory usage, and compiler diagnostics.

## Build log checksums

- S2 UTF-8 log SHA-256: `824103022E0A3459CFD3DA0BD6F245A5D2FA5221000E970B505300E834F2311B`
- S3 UTF-8 log SHA-256: `B0E4A9AD8874ED2674A8DE3189C4B2E966BCDC7EDFB1DFEE5938353B75A1D0D0`
