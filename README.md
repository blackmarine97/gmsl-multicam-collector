# GMSL Multi-Channel Video & Sensor Collector (Simulation)

A C++17 application that collects 4 GMSL camera channels (2 MP, 20–30 fps) together with temperature, humidity and acceleration sensors — fully simulated, no hardware required.

- **Synchronized capture**: each channel captures asynchronously on its own thread, and capture timestamps across all channels stay within **2 ms**. Measured maximum over 30 s at 30 fps × 4 channels: **783 µs**.
- **H.264 encoding**: libx264. Files are split at a fixed interval, and every channel splits on the same frame set.
- **Sensors**: temperature 1 Hz, humidity 1 Hz, 3-axis acceleration 100 Hz, on the same monotonic clock as the video.
- **Remote integration**: status reports via HTTP POST (OpenAPI server), control commands via MQTT. The whole system runs with Docker Compose.

| Document | Contents |
|---|---|
| [docs/DESIGN.md](docs/DESIGN.md) | Architecture, class & sequence diagrams, design rationale, SOLID mapping (Korean) |
| [docs/DEVLOG.md](docs/DEVLOG.md) | Problem-solving log: bugs found, root-cause analysis, measurements (Korean) |
| [docs/GOOD_CODE.md](docs/GOOD_CODE.md) | Essay: what "good code" means (Korean) |
| [server/openapi.yaml](server/openapi.yaml) | Status reporting API specification (spec-first) |

---

## 1. Build

### Requirements
- Linux (tested on Ubuntu 22.04) or WSL2. Real GMSL targets (e.g. Jetson) run Linux, so the code uses POSIX sockets.
- g++ 9 or newer (C++17), CMake 3.20 or newer, make
- Optional: `libx264-dev`, `nasm`, `nlohmann-json3-dev`, `libgtest-dev`

If a library is not installed, CMake downloads and builds a pinned version itself, so no root access is required.

| Dependency | Preferred | Fallback |
|---|---|---|
| libx264 | pkg-config / system library | Built from a pinned commit (`b35605a`, stable branch). Uses assembly optimizations if `nasm` is available |
| nlohmann/json | `find_package` | Downloads v3.11.3 |
| cpp-httplib | `find_package` | Downloads v0.18.1 |
| GoogleTest | `find_package` | Downloads v1.15.2 |

```bash
sudo apt install build-essential cmake pkg-config libx264-dev nasm nlohmann-json3-dev libgtest-dev   # optional
```

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
```

```bash
cmake --build build -j
```

> If x264 is built from source without `nasm`, it lacks assembly and encodes several times slower; real-time 2 MP × 4 may not keep up. Installing `libx264-dev` or `nasm` is recommended.

## 2. Run

```bash
./build/src/gmsl_collector --config config/default.json --duration 30 --no-mqtt --no-status
```

| Main options | Description |
|---|---|
| `--duration <s>` | Stop after N seconds (0 = until Ctrl+C) |
| `--channels`, `--resolution WxH`, `--fps` | Channel count (1–8), resolution, frame rate (20–30) |
| `--sync-mode fsync\|freerun` | Shared trigger (default) / per-sensor free-running oscillator (for comparison) |
| `--segment <s>` | File split interval |
| `--status-url`, `--no-status` | HTTP status server / disable |
| `--mqtt-host`, `--mqtt-port`, `--no-mqtt` | MQTT broker / disable |
| `--print-config` | Print the effective configuration and exit |

Every config file key is optional; missing keys use the defaults, and command-line options override the config file.

### Output layout
```
output/
├── config_used.json             effective configuration
├── sync_log.csv                 per-set channel timestamps and skew (raw evidence for sync verification)
├── segments.csv                 closed segments (channel, index, frames, first/last set_id, starts with keyframe)
├── ch0/ch0_seg000000.h264       Annex-B H.264 (every segment starts with SPS/PPS/IDR)
├── ch0/ch0_seg000000.frames.csv per-frame set_id, capture_ts_ns, pts
├── ch1/ … ch3/
├── sensors/imu0_seg000000.csv   timestamp_ns,x,y,z (same clock as video)
└── run_summary.json             full status at shutdown + sync statistics
```

### Full system (Docker)

```bash
docker compose up --build
```

| Service | Address | Role |
|---|---|---|
| `status-server` | http://localhost:8080 | Status server implementing the OpenAPI spec |
| `swagger-ui` | http://localhost:8081 | API docs / try-it-out |
| `mosquitto` | localhost:1883 | MQTT broker |
| `collector` | — | The collector. Writes to `./output-docker` |
| `status-mock` (profile `mock`) | http://localhost:4010 | Prism mock server generated from `openapi.yaml` alone (contract check) |

MQTT control examples (uses the broker container; nothing to install locally):

```bash
scripts/send_command.sh set_fps '{"fps":25}'
```

```bash
scripts/send_command.sh stop_recording
```

```bash
curl -s http://localhost:8080/api/v1/devices/gmsl-sim-01/status/latest
```

| Command (`gmsl/<deviceId>/cmd`) | Parameters | Effect |
|---|---|---|
| `start_recording` / `stop_recording` | — | Start/stop recording (capture and sync keep running) |
| `set_fps` | `fps` (20–30) | Change the FSYNC trigger period, applied to all channels at once |
| `set_segment_duration` | `seconds` (1–3600) | Change the split interval |
| `set_bitrate` | `kbps` (100–50000) | Applied from the next segment |
| `force_keyframe` | — | All channels emit an IDR on the same set |
| `report_status` | — | Send an HTTP status report immediately |
| `ping`, `help` | — | Liveness check / list commands |

Every command is answered on `gmsl/<deviceId>/cmd/ack` with `{"id","command","ok","message","data"}`, including an error reply for malformed JSON. Connection state is kept as a retained message on `gmsl/<deviceId>/online`; on an abnormal disconnect the broker publishes `"false"` via the Last Will.

## 3. Verifying synchronization

**Pass criterion**: for each set (the 4 channel frames belonging to one capture instant), `max(capture_ts) - min(capture_ts) ≤ 2 ms`.
`capture_ts` is the sensor exposure time, not the host arrival time. Each channel adds a random 3–15 ms transport delay, so arrival order changes constantly, but the verdict is based on exposure time.

### Option A: all in one (server + collector + verification)

```bash
scripts/run_demo.sh
```

### Option B: verify an existing output directory

```bash
python3 scripts/verify_sync.py output --threshold-ms 2
```

```bash
python3 scripts/inspect_h264.py output
```

`verify_sync.py` does not use the collector's internal statistics; it recomputes everything from the output files alone:

1. Recomputes the skew of every set from the raw per-channel timestamps in `sync_log.csv` and checks it is ≤ 2 ms
2. Checks the logged skew matches the recomputed value
3. Cross-checks each `chN/*.frames.csv` frame timestamp against `sync_log.csv`
4. Checks every set landed in the same segment index on every channel (aligned split points)
5. Checks every segment starts with a keyframe
6. Checks per-channel frame period, jitter, and that fps is within 20–30

### Measured results (WSL2 Ubuntu 22.04, 12 cores, 4ch × 1920×1080 × 30 fps, 30 s)

The raw output is in `samples/fsync_run/`.

```
  sets: 901   complete: 899   partial: 2        (partial 2 = simulated link loss, 0.05%)
  skew (complete sets): mean 321.7 us  p50 304.7  p95 582.9  p99 693.8  max 783.2 us
      0-250  us    321  ###########################
    250-500  us    467  ########################################
    500-750  us    108  #########
    750-1000 us      3
   >=2000us          0
  [PASS] complete sets within 2.0 ms: 899/899 in spec, max 783.2 us
  [PASS] frame files agree with sync log: 3602 frames cross-checked, 0 mismatches
  [PASS] segments aligned across channels: 3 segments x 4 ch, 0 sets split across segment boundaries
  [PASS] every segment starts with a keyframe
  [PASS] per-channel frame rate in 20..30 fps: ch0=30.0, ch1=29.99, ch2=30.0, ch3=30.0
RESULT: PASS
```

**Control experiment (free-run)**: without the trigger, each sensor runs on its own oscillator (`--sync-mode freerun`). Their phases differ, so not a single complete set forms and verification **FAILS** (`samples/freerun_run/verify_sync.txt`). This shows the 2 ms result comes from the shared FSYNC trigger design rather than chance, and that the verification script actually catches violations. See [DESIGN.md §5](docs/DESIGN.md#5-동기화-설계) for the full analysis.

## 4. Tests

```bash
scripts/run_tests.sh
```

```bash
scripts/run_tests.sh --sanitize
```

| Suite | Count | Covers |
|---|---|---|
| C++ unit (`-L unit`) | 66 | Queue, buffer pool, histogram, sync algorithm (incl. an arrival-order-independence property test), segment scheduler, MQTT codec (byte-exact against the spec), command parsing & dispatch, controller input validation, sensors, x264 (SPS/PPS/IDR), channel recorder, status reporter (backoff), config & CLI |
| C++ integration (`-L integration`) | 12 | Full pipeline (skew, splitting and bitstream verified from files), FSYNC vs free-run, margin under 2× jitter, HTTP reporting (in-process server; capture unaffected when the server is down), MQTT (fake broker over real TCP: command & ack, reconnect & resubscribe, keep-alive, remote control of a running pipeline) |
| Python | 5 | Status server contract tests (`server/test_status_server.py`) |
| Python smoke | 26 checks | Whole system with real processes (`scripts/smoke_test.py`): starts the status server and collector as separate processes and checks exit codes, output files, `verify_sync.py`, `inspect_h264.py`, reports received by the server, `run_summary.json`, rejection of invalid config, and graceful shutdown on SIGINT |

The smoke test can also be run on its own (defaults: 4ch, 1920×1080, 30 fps, 8 s):

```bash
python3 scripts/smoke_test.py --bin build/src/gmsl_collector
```

All 78 C++ tests pass in Release, **AddressSanitizer + UBSan** and **ThreadSanitizer** builds, with zero sanitizer reports. The GCC 11 TSan false positive on `condition_variable::wait_for` and its workaround are described in [DEVLOG §6](docs/DEVLOG.md#6-threadsanitizer가-경고-450개를-냈다-도구-버그-확인과-우회).

All tests run with `ctest` alone — no external broker or server. The MQTT integration tests use an in-process broker (`tests/support/FakeMqttBroker`) that speaks real MQTT 3.1.1 over TCP.

## 5. Sample data (`samples/`)

| Path | Contents |
|---|---|
| `fsync_run/` | Raw output of the measurement above: `sync_log.csv` (901 sets), `segments.csv`, first ch0 segment (`.h264` + `.frames.csv`), sensor CSVs, `run_summary.json`, verification results |
| `freerun_run/` | Control experiment output (verification FAILS) |
| `status_report.json` | One `DeviceStatus` document actually received by the server (input to the Python contract tests) |

## 6. Project layout

```
src/
  core/      clock abstraction, BoundedQueue, FrameBufferPool, histogram, logger
  capture/   FSYNC trigger, simulated GMSL camera, test pattern
  sync/      FrameSynchronizer (pure algorithm), SyncStage (thread), monitor, CSV logger
  codec/     IVideoEncoder, X264Encoder
  storage/   segment scheduler, H.264 file writer, channel recorder, dispatcher, manifest
  sensor/    sensor interface & simulators, sampler, recorder
  control/   command parsing, dispatcher, recording command handlers (transport-agnostic)
  net/       TCP socket, MQTT codec & client, MQTT control channel, HTTP client, status reporter
  app/       config, CLI, RecordingController, StatusAggregator, Application (composition root), main
tests/       unit/, integration/, support/ (fake broker, NAL parser)
server/      openapi.yaml, status_server.py, Dockerfile, contract tests
scripts/     verify_sync.py, inspect_h264.py, smoke_test.py, run_demo.sh, run_tests.sh, send_command.sh
```

## 7. Known limitations

- **Linux only**: uses POSIX sockets. On Windows, run it in WSL2 or Docker.
- **Raw H.264, no container**: avoids a libavformat dependency within the assignment scope. Frame-accurate timing lives in `.frames.csv`. To wrap in MP4, e.g. `ffmpeg -r 30 -i ch0_seg000000.h264 -c copy out.mp4`
- **MQTT publishes at QoS 0, subscribes at QoS 1**: command acks are matched by request ID, so if an ack is lost the controller re-sends the request. Rationale in DESIGN.md §9.3.
- **Docker setup not verified**: the development environment (WSL) had no Docker, so the full compose stack was never started. Its components (collector binary, `status_server.py`, MQTT protocol) were each verified by the tests above and `run_demo.sh`.
