# GMSL Multi-Channel Video & Sensor Collector (Simulation)

A C++17 application that collects 4 GMSL camera channels (2 MP, 20–30 fps) together with temperature, humidity and acceleration sensors — fully simulated, no hardware required.

- **Synchronized capture**: each channel captures asynchronously on its own thread, and capture timestamps across all channels stay within **2 ms**. Measured maximum over 30 s at 30 fps × 4 channels: **783 µs**.
- **H.264 encoding**: libx264. Files are split at a fixed interval, and every channel splits on the same frame set.
- **Sensors**: temperature 1 Hz, humidity 1 Hz, 3-axis acceleration 100 Hz, on the same monotonic clock as the video. Sensor file N covers exactly the time of video segment N.
- **Inputs**: simulated GMSL cameras (default), recorded video files and network streams (RTSP/HLS/UDP/HTTP) through ffmpeg, USB webcams through OpenCV, V4L2 devices; sensors simulated or replayed from CSV logs. Sample inputs are in `samples/input/`.
- **Remote integration**: status reports via HTTP POST every 20–30 s to an OpenAPI server, which serves `GET /status` and forwards `POST /control` to the collector over MQTT. The whole system runs with Docker Compose.
- **Self-recovery**: a channel that stops delivering is detected and reconnected with backoff while the others keep recording. MQTT and HTTP reconnect too.

Beyond the assignment: MP4 output, disk retention, Prometheus metrics and a Grafana dashboard, TLS and token auth, a V4L2 backend for real cameras, GitHub Actions CI, a 4-channel preview and a sensor alignment tool. See [§8](#8-additional-features).

| Document | Contents |
|---|---|
| [docs/DESIGN.md](docs/DESIGN.md) | Architecture, class & sequence diagrams, design rationale, SOLID mapping (Korean) |
| [docs/DEVLOG.md](docs/DEVLOG.md) | Problem-solving log: bugs found, root-cause analysis, measurements (Korean) |
| [docs/GOOD_CODE.md](docs/GOOD_CODE.md) | Essay: what "good code" means (Korean) |
| [server/openapi.yaml](server/openapi.yaml) | Status and control API specification (spec-first) |

---

## 1. Build

### Requirements
- Linux (tested on Ubuntu 22.04) or WSL2. Real GMSL targets (e.g. Jetson) run Linux, so the code uses POSIX sockets.
- g++ 9 or newer (C++17), CMake 3.20 or newer, make
- Optional: `libx264-dev`, `nasm`, `nlohmann-json3-dev`, `libgtest-dev`, `libcurl4-openssl-dev`, `libopencv-videoio-dev`, `libopencv-imgproc-dev`
- At run time, `ffmpeg` on `PATH` for the file and network inputs (not needed for the default simulated cameras)

If a library is not installed, CMake downloads and builds a pinned version itself, so no root access is required.

| Dependency | Preferred | Fallback |
|---|---|---|
| libx264 | pkg-config / system library | Built from a pinned commit (`b35605a`, stable branch). Uses assembly optimizations if `nasm` is available |
| nlohmann/json | `find_package` | Downloads v3.11.3 |
| cpp-httplib | `find_package` | Downloads v0.73.0 |
| GoogleTest | `find_package` | Downloads v1.15.2 |
| libcurl | `find_package` (7.68+) | Status reports use the built-in cpp-httplib client instead |
| OpenCV (videoio, imgproc) | System library | Webcams are read with `ffmpeg` instead of `cv::VideoCapture` |

```bash
sudo apt install build-essential cmake pkg-config libx264-dev nasm nlohmann-json3-dev libgtest-dev libcurl4-openssl-dev libopencv-videoio-dev libopencv-imgproc-dev ffmpeg   # optional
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
| `--container h264\|mp4` | Raw stream or MP4 (plays anywhere, keeps frame times) |
| `--status-url`, `--no-status` | HTTP status server / disable |
| `--mqtt-host`, `--mqtt-port`, `--no-mqtt` | MQTT broker / disable |
| `--print-config` | Print the effective configuration and exit |

Every config file key is optional; missing keys use the defaults, and command-line options override the config file.

### Recorded inputs: video files and sensor CSVs

```bash
./build/src/gmsl_collector --config config/file_input.json
```

[config/file_input.json](config/file_input.json) records the four clips in `samples/input/` (`ch0.mp4`…`ch3.mp4`) and replays the three sensor logs there. ffmpeg decodes the clips, so any format it reads works. Each FSYNC pulse takes the next frame of every file and stamps it with the pulse time, so the recording passes `verify_sync.py` just like the simulated cameras. Clips loop by default (`video.loop`), and sensor rows are replayed at their recorded speed (`sensors.loop`).

```json
{ "video": { "backend": "file", "inputs": ["a.mp4", "b.mkv", "c.mp4", "d.h264"], "loop": true },
  "sensors": { "source": "csv", "temperatureCsv": "temp.csv", "humidityCsv": "hum.csv",
               "accelerationCsv": "imu.csv" } }
```

CSV format: a `time_s,value` header (temperature, humidity) or `time_s,x,y,z` (acceleration), then one row per sample. Only time differences matter. A bad file stops the collector at startup with the file and line number.

### Live inputs: webcams and network streams

```json
{ "video": { "backend": "webcam", "channels": 1, "inputs": ["/dev/video0"] } }
```

```json
{ "video": { "backend": "network", "channels": 2,
             "inputs": ["rtsp://192.168.0.10/stream1", "udp://0.0.0.0:5000"] } }
```

The webcam is asked for `width`×`height` at `fps` in `video.webcamFormat` (default `mjpeg`). OpenCV's `VideoCapture` opens it, the camera picks its nearest mode, and frames are scaled to the configured size. MJPEG is the default because many UVC webcams open in raw YUYV at full size, which USB 2 carries at only a few fps. `"yuyv422"` asks for raw frames and `""` leaves the format to the camera. The camera keeps its own clock, so frames need not be evenly spaced: a C920 asked for 30 fps delivers one every 32 ms with a 48 ms step after about every tenth, 29.95 fps on average. When a link stretches those longer steps, as USB/IP did, `verify_sync.py` counts them as lost frames, sees 31 fps between the rest and needs `--max-fps 32`. A live input is slow to open and can pause for longer than a GMSL link does (USB hiccups, an RTSP keyframe wait), so for the V4L2, webcam and network backends `health.stallTimeoutMs` defaults to 3000 and `health.reconnectMaxMs` to 10000 instead of 500 and 1000.

An HLS playlist (a URL whose path ends in `.m3u8`) arrives in whole segments, so ffmpeg reads it at the video's own rate and stays a few segments behind the live edge.

Live sources run on their own clocks. Webcam frames carry the driver's capture time and network frames the time they arrive; both are matched in software only, so several live channels do not meet the 2 ms bound of a shared FSYNC. A source that drops out is reconnected by the channel supervisor, as with V4L2. To try the network input without a camera, stream a test pattern locally:

```bash
ffmpeg -re -f lavfi -i testsrc=size=1280x720:rate=30 -c:v mpeg2video -f mpegts udp://127.0.0.1:5000
```

### Output layout
```
output/
└── run_20261203T142251/          one directory per start (UTC), so a restart never overwrites a recording
    ├── config_used.json             effective configuration
    ├── sync/sync_log_seg000000.csv  per-set channel timestamps and skew (raw evidence for sync verification)
    ├── segments.csv                 closed segments (channel, index, frames, first/last set_id, starts with keyframe)
    ├── ch0/ch0_seg000000.h264       Annex-B H.264 (every segment starts with SPS/PPS/IDR)
    ├── ch0/ch0_seg000000.frames.csv per-frame set_id, capture_ts_ns, pts
    ├── ch1/ … ch3/
    ├── sensors/imu0_seg000000.csv   timestamp_ns,x,y,z (same clock as video)
    └── run_summary.json             full status at shutdown + sync statistics
```

The Python tools accept either one run or the whole output directory; for the latter they use the newest run. Only one collector can use an output directory at a time.

### Full system (Docker)

```bash
mkdir -p output-docker && HOST_UID=$(id -u) HOST_GID=$(id -g) docker compose up --build
```

The ports are open to this machine only, because nothing in this setup asks for a password. `BIND_ADDRESS=0.0.0.0` opens them to the network; turn on [TLS and authentication](#tls-and-authentication) first.

| Service | Address | Role |
|---|---|---|
| `status-server` | http://localhost:8080 | Status server implementing the OpenAPI spec |
| `swagger-ui` | http://localhost:8081 | API docs / try-it-out |
| `mosquitto` | localhost:1883 | MQTT broker |
| `collector` | — | The collector. Writes to `./output-docker` |
| `status-mock` (profile `mock`) | http://localhost:4010 | Prism mock server generated from `openapi.yaml` alone (contract check) |

The collector reports its status to the server with `POST /status` about 1 s after it starts and then every 20 s (`status.intervalSec`, 20–30 s). Read the latest one, including fps, queue lengths, the saved files (`storage.files`), sync and sensor status:

```bash
curl -s http://localhost:8080/status
```

The three sections of the assignment's example are all a report needs. Without a `deviceId` it is stored as device `unnamed`, which does not get in the way of a running collector:

```bash
curl -s -X POST http://localhost:8080/status -H 'Content-Type: application/json' -d '{"channel_status":[{"id":0,"fps":28,"queue_length":5}],"sync_status":{"max_offset_ms":1.8,"locked":true},"sensor_status":{"temperature":24.5,"humidity":60.2,"acceleration":0.03}}'
```

Control through the server: `POST /control` publishes the command on the MQTT topic `video/control`, addressed to the collector by `deviceId`, and returns the collector's ack (`start` and `stop` start and stop recording; any command in the table below passes through by name):

```bash
curl -s -X POST http://localhost:8080/control -H 'Content-Type: application/json' -d '{"command":"stop"}'
```

```bash
curl -s -X POST http://localhost:8080/control -H 'Content-Type: application/json' -d '{"command":"set_fps","params":{"fps":25}}'
```

| `POST /control` reply | Meaning |
|---|---|
| 200 | The collector carried out the command; `ack` holds its reply |
| 422 | The collector rejected it (e.g. fps out of range); `error` says why |
| 504 | No ack within 5 s: the collector is not connected to the broker |
| 502 / 503 | Broker unreachable / server started without `--mqtt-host` |
| 403 | Sent by a web page that is not allowed (see [§8](#tls-and-authentication)) |
| 400 / 404 | Invalid body or several devices and no `deviceId` / no device has reported yet |

With several collectors, name one: `?deviceId=` on `GET /status`, `"deviceId"` in the `POST /control` body. A restarted server still knows the devices that reported in the last hour, from its data directory.

The same commands can also go straight to the broker, without the server:

```bash
scripts/send_command.sh set_fps '{"fps":25}'
```

| Command (`gmsl/<deviceId>/cmd`) | Parameters | Effect |
|---|---|---|
| `start_recording` / `stop_recording` | — | Start/stop recording (capture and sync keep running) |
| `set_fps` | `fps` (20–30) | Change the FSYNC trigger period, applied to all channels at once |
| `set_segment_duration` | `seconds` (0.5–3600) | Change the split interval |
| `set_bitrate` | `kbps` (100–50000) | Applied from the next segment |
| `force_keyframe` | — | All channels emit an IDR on the same set |
| `report_status` | — | Send an HTTP status report immediately |
| `ping`, `help` | — | Liveness check / list commands |
| `inject_link_failure` | `channel`, `seconds` | Simulated hardware only: drops one camera link to exercise recovery |

Commands must be sent live: one the broker has stored (published with `-r`) is ignored, or an old `stop` would end every later recording. Every command is answered on `gmsl/<deviceId>/cmd/ack` with `{"id","command","ok","message","data"}`, including an error reply for malformed JSON. Connection state is kept as a retained message on `gmsl/<deviceId>/online`; on an abnormal disconnect the broker publishes `"false"` via the Last Will.

MQTT topics:

| Topic | Direction | Content |
|---|---|---|
| `video/status` | collector → | Status document every 5 s (`mqtt.statusIntervalSec`) and once more on a clean stop (`"state":"idle"`), retained. After a crash the last one stays; `online` then says `false` |
| `video/control` | → collector | `start`, `stop` as a bare word, or any command as JSON; ack on `video/control/ack`. `POST /control` publishes here |
| `gmsl/<deviceId>/cmd` | → collector | Command JSON for one device |
| `gmsl/<deviceId>/cmd/ack` | collector → | Ack for each command |
| `gmsl/<deviceId>/online` | collector → | `true` / `false`, retained, Last Will |
| `gmsl/<deviceId>/event` | collector → | Channel down / recovered |

`video/status` and `video/control` are the topics the assignment names. Several collectors can share `video/control`: a command with a `"deviceId"` is obeyed and answered by that one only, and one without it by all of them. `video/status` holds the last document of whichever collector published it, so give each its own topic there (`mqtt.statusTopic`; `mqtt.controlTopic` can be changed too, and the server follows with `--mqtt-control-topic`, for example `gmsl/{deviceId}/cmd`).

```bash
docker compose exec mosquitto mosquitto_pub -t video/control -m stop
```

```bash
docker compose exec mosquitto mosquitto_sub -t video/status -C 1
```

The status document, over HTTP and MQTT alike, starts with the three sections of the assignment's example: `channel_status` (`id`, `fps`, `queue_length`), `sync_status` (`max_offset_ms`, `locked`) and `sensor_status` (`temperature`, `humidity`, `acceleration`). `sync_status` describes the last 300 sets (10 s at 30 fps), so one bad set does not mark the system unsynchronized forever; `locked` is true when most recent sets are complete and every complete one is within 2 ms. `acceleration` is the magnitude with gravity removed (about 0 at rest). The detailed counters follow under `video`, `sync`, `sensors`, `control` and `storage`.

## 3. Verifying synchronization

**Pass criterion**: for each set (the 4 channel frames belonging to one capture instant), `max(capture_ts) - min(capture_ts) ≤ 2 ms`.
`capture_ts` is the sensor exposure time, not the host arrival time. Each channel adds a random 3–15 ms transport delay, so arrival order changes constantly, but the verdict is based on exposure time.

The skew of every set is judged before its frames reach the encoders. A set over the limit is recorded and reported by default (`outOfSpecSets`, `within_spec` in the sync log); with `"sync": {"dropOutOfSpec": true}` it is left out of the recording on every channel and counted in `sync.skippedSets`. The sync log still lists it, so `verify_sync.py` still reports the violation.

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

1. Recomputes the skew of every set from the raw per-channel timestamps in `sync/sync_log_seg*.csv` and checks it is ≤ 2 ms
2. Checks that at least 95 % of the sets are complete (`--min-complete`)
3. Checks the logged skew matches the recomputed value
4. Cross-checks each `chN/*.frames.csv` frame timestamp, and the segment it is in, against the sync log
5. Checks every set landed in the same segment index on every channel (aligned split points)
6. Checks every segment starts with a keyframe
7. Checks per-channel frame period, jitter, and that fps is within the run's configured range (`video.minFps`–`video.maxFps` from `config_used.json`, 20–30 by default; override with `--min-fps`/`--max-fps`)
8. Checks video segments were recorded at all, so a sync log without any video file fails

`inspect_h264.py` also fails when there is no segment to inspect. Both skip a half-written row that a full disk can leave in `segments.csv`. The tools have their own tests (`scripts/test_verify_tools.py`), so a false PASS would be caught.

### Measured results (WSL2 Ubuntu 22.04, 12 cores, 4ch × 1920×1080 × 30 fps, 30 s)

The complete recording is in `samples/fsync_run/`, so the result can be checked without building anything:

```bash
python3 scripts/verify_sync.py samples/fsync_run
```

```bash
python3 scripts/inspect_h264.py samples/fsync_run
```

```
  channels: [0, 1, 2, 3]   sets: 901   complete: 899   partial: 2
  skew (complete sets): mean 321.7 us  p50 304.7  p95 582.9  p99 693.8  max 783.2 us
  skew histogram:
        0-250  us    321  ###########################
      250-500  us    467  ########################################
      500-750  us    108  #########
      750-1000 us      3
      >=2000us       0
  ch0: period median 33.339 ms (30.0 fps), jitter sd 0.224 ms
  ch1: period median 33.345 ms (30.0 fps), jitter sd 0.201 ms
  ch2: period median 33.335 ms (30.0 fps), jitter sd 0.212 ms
  ch3: period median 33.336 ms (30.0 fps), jitter sd 0.224 ms
  [PASS] complete sets within 2.0 ms: 899/899 in spec, max 783.2 us
  [PASS] complete-set ratio >= 95%: 899/901 = 99.78% (partial sets = frames lost on a link)
  [PASS] logged skew == recomputed skew: 0 mismatches
  [PASS] video segments recorded: 12 segment files, 3602 frames
  [PASS] frame files agree with sync log: 3602 frames cross-checked, 0 mismatches, 0 segment files removed by retention
  [PASS] segments aligned across channels: 3 segments x 4 ch, 0 sets split across segment boundaries
  [PASS] every segment starts with a keyframe: 0 bad: []
  [PASS] per-channel frame rate in 20..30 fps: ch0=30.0, ch1=30.0, ch2=30.0, ch3=30.0
RESULT: PASS
```

The empty histogram rows between 1000 and 2000 us are left out here. The two partial sets are frames lost on the simulated link (0.05 % per frame).

**CPU and memory** (same machine, 1920×1080 at 30 fps, `ultrafast`, 20 s; user + system time and peak resident memory of the collector process, including the simulated cameras drawing their frames):

| Channels | CPU | Peak memory |
|---|---|---|
| 3 | 1.12 cores of 12 | 243 MB |
| 4 | 1.42 cores of 12 | 304 MB |

Loading the OpenCV libraries accounts for about 35 MB of this; a build without OpenCV (and libcurl) peaked at 211 MB and 269 MB.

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
| C++ unit (`-L unit`) | 220 | Queue, buffer pool, histogram, sync algorithm (incl. an arrival-order-independence property test), sync window and `locked`, sync log files and sensor files split at the video's segment boundaries, channel supervisor, MP4 muxer, retention, saved-file list, pixel formats, device camera (fake device), file/webcam/network sources (fake device, manual trigger), asynchronous segment writer (ordering, error hand-off, close waits), CSV sensor replay, Prometheus format, segment scheduler, MQTT codec (byte-exact against the spec), command parsing & dispatch, controller input validation, sensors, x264 (SPS/PPS/IDR), channel recorder, recording dispatcher (sets over the skew limit), stage threads (exceptions reach the owner), status reporter (backoff), config & CLI (incl. the 20–30 s report interval) |
| C++ integration (`-L integration`) | 48 | Full pipeline (skew, splitting and bitstream verified from files), channel recovery after a link failure, metrics endpoint, missing V4L2 devices, FSYNC vs free-run, margin under 2× jitter, HTTP reporting (in-process server; capture unaffected when the server is down), MQTT (fake broker over real TCP: command & ack, reconnect & resubscribe, keep-alive, remote control of a running pipeline, `video/status` and `video/control`), libcurl client, real ffmpeg (decoding, sample files through the whole pipeline with zero partial sets, a live UDP stream, an HLS playlist, an RTSP camera that drops its connection; skipped without ffmpeg), OpenCV device (colours and scaling of a decoded clip, missing camera) |
| Python tools | 11 | `scripts/test_verify_tools.py`: `verify_sync.py`, `inspect_h264.py` and `align_sensors.py` give the right verdict on synthetic runs (a log without video, a 60 fps run, a half-written manifest row, a limit for a sensor without data) |
| Python | 54 | Status server contract tests (`server/test_status_server.py`): reports restored after a restart, limits (slow and too many connections, clients that do not read their answer, waiting commands, a stalled TLS handshake, device count, memory, file size), a full disk, requests from web pages, hostile JSON, `POST /status` (incl. the assignment's example as printed), `GET /status`, `POST /control` against an in-process MQTT broker that answers like the collector (ack matching, rejection, device offline, broker down), MQTT encoding |
| Python smoke | 44 checks | Whole system with real processes (`scripts/smoke_test.py`): starts the status server and collector as separate processes and checks exit codes, output files, `verify_sync.py`, `inspect_h264.py`, reports received by the server, `run_summary.json`, rejection of invalid config, graceful shutdown on SIGINT, MP4 output, playback of MP4 files and complete sensor rows after the collector is killed, the storage limit, other programs' files in the output directory, and restarts keeping earlier recordings |
| Real broker | 31 checks, 41 with TLS | `scripts/test_real_broker.sh` against real Mosquitto: commands, events, `video/status` and `video/control`, broker restart, Last Will, and `GET /status` / `POST /control` from the status server through the broker to a running collector; a TLS build adds MQTT over TLS and HTTPS, including rejected certificates and tokens |

The smoke test can also be run on its own (defaults: 4ch, 1920×1080, 30 fps, 8 s):

```bash
python3 scripts/smoke_test.py --bin build/src/gmsl_collector
```

All 268 C++ tests (265 in a build without OpenCV, which leaves out its 3 device tests) pass in Release (with and without TLS), **AddressSanitizer + UBSan** and **ThreadSanitizer** builds, with zero sanitizer reports. The GCC 11 TSan false positive on `condition_variable::wait_for` and its workaround are described in [DEVLOG §6](docs/DEVLOG.md#6-threadsanitizer가-경고-450개를-냈다-도구-버그-확인과-우회).

**Coverage**: the C++ tests execute **91.0 %** of the 4,644 lines in `src/` (measured without libcurl, so its client is not included; `main.cpp` runs only in the smoke test and is not counted).

| app | capture | codec | control | core | net | sensor | storage | sync |
|---|---|---|---|---|---|---|---|---|
| 89.1 % | 83.9 % | 89.2 % | 92.7 % | 93.6 % | 91.6 % | 95.9 % | 96.0 % | 96.4 % |

The largest gaps are `V4l2Device.cpp` (12.5 %) and the camera part of `OpenCvVideoDevice.cpp` (63.1 % overall), which need a real camera. CI fails below 85 %. The script needs only GCC's `gcov`:

```bash
python3 scripts/coverage.py
```

All tests run with `ctest` alone — no external broker or server. The MQTT integration tests use an in-process broker (`tests/support/FakeMqttBroker`) that speaks real MQTT 3.1.1 over TCP.

## 5. Sample data (`samples/`)

| Path | Contents |
|---|---|
| `input/` | **Inputs** for `config/file_input.json`: four 10 s 640×360 clips (`ch0.mp4`…`ch3.mp4`, each with a moving bar that advances one step per frame) and sensor logs (`temperature.csv`, `humidity.csv` 1 Hz × 120 s; `acceleration.csv` 100 Hz × 20 s with two bumps). Rebuilt by `scripts/make_sample_inputs.py` |
| `fsync_run/` | The complete 30 s recording measured above (4 channels × 3 segments, 1920×1080, 7 MB): video with `.frames.csv`, sync logs, sensor CSVs, `segments.csv`, `run_summary.json`, and the output of the verification tools, which pass on it |
| `freerun_run/` | Control experiment: sync log and verification result without the video, recorded when the log was still one file per run (verification FAILS, as intended) |
| `recovery_run/` | 1080p run where ch1 loses its link for 2 s: events, summary, verification |
| `mosaic_frame.png` | One frame of `scripts/preview_mosaic.py` |
| `status_report.json` | One `DeviceStatus` document actually received by the server (input to the Python contract tests) |

## 6. Project layout

```
src/
  core/      clock abstraction, BoundedQueue, FrameBufferPool, histogram, logger
  capture/   FSYNC trigger, simulated GMSL camera, test pattern, V4L2 device camera,
             file and network sources (ffmpeg), webcam source (OpenCV)
  sync/      FrameSynchronizer (pure algorithm), SyncStage (thread), monitor, CSV logger
  codec/     IVideoEncoder, X264Encoder
  storage/   segment scheduler, H.264/MP4 writers, asynchronous (storage-thread) writer, channel recorder,
             dispatcher, manifest, retention, run directory
  sensor/    sensor interface, simulators, CSV replay, sampler, recorder
  control/   command parsing, dispatcher, recording command handlers (transport-agnostic)
  net/       TCP socket, MQTT codec & client, MQTT control channel, HTTP clients (libcurl, cpp-httplib), status reporter
  app/       config, CLI, RecordingController, StatusAggregator, Application (composition root), main
tests/       unit/, integration/, support/ (fake MQTT broker, fake RTSP camera, fake video device, NAL parser)
server/      openapi.yaml, status_server.py, Dockerfile, contract tests
scripts/     verify_sync.py, inspect_h264.py, smoke_test.py, test_real_broker.sh, preview_mosaic.py,
             align_sensors.py, make_sample_inputs.py, coverage.py, run_demo.sh, run_tests.sh, send_command.sh
docker/      Mosquitto, Prometheus and Grafana configuration
```

## 7. Known limitations

- **Linux only**: uses POSIX sockets. On Windows, run it in WSL2 or Docker.
- **A crash loses the last second**: a segment being written when the process dies stays as `.part` and plays up to about the last second, in both formats (see [§8](#mp4-output)). Sensor and sync log rows go to the file one by one and are kept. The files are not synced to the disk each time, so a power cut can lose more; that has not been tested.
- **MQTT publishes at QoS 0, subscribes at QoS 1**: command acks are matched by request ID, so if an ack is lost the controller re-sends the request. Rationale in DESIGN.md §9.3.
- **Docker**: the main stack was run by hand on Docker Desktop with WSL 2 (status reports, MQTT commands, link failure and recovery; a recording of 41 segments on each of 4 channels passed verification with a maximum skew of 982 us). The Grafana dashboard was checked in a browser: all six panels show data, and an injected link failure appears in the channel, frame rate and loss panels. CI builds the same stack, sends it commands and verifies its recording on every push.
- **Webcam tested only through WSL**: a Logitech C920 was recorded through OpenCV at 1280×720 for 20 s, attached to WSL 2 with usbipd-win: 553 frames, no reconnect, and `inspect_h264.py` passed. `verify_sync.py` passed every check but the frame rate (31.3 fps between frames, 28.7 fps on average; see above). The same camera plugged straight into the PC was read by a small Windows program and passed to the collector as an HTTP stream: 575 frames in 20 s, none lost in the collector, and both tools passed. The `webcam` backend itself has still not run on a Linux machine with the camera on its own USB port. See DEVLOG §17, §20 and §22. A real RTSP camera has not been tried: RTSP is tested with a small in-process RTSP server (`tests/support/FakeRtspServer`) that a real ffmpeg connects to (H.264 over RTP/TCP), including a dropped connection. HLS was tested with a local 30 fps stream only (601 frames in 20 s).
- **No encryption or authentication by default**: the sample broker and status server accept anyone who can reach them, so out of the box they listen on this machine only (see [§8](#tls-and-authentication)). Reading status needs no token even when `--auth-token` is set. The password of an RTSP camera is hidden in logs and files, but other users of the same machine can see it in the `ffmpeg` command line (`ps`).
- **One slow channel slows all**: if one channel cannot encode or store fast enough for more than about a second, the sync thread waits for it, so frames are dropped on every channel. This keeps the same sets in every channel's recording; see [DESIGN.md §7](docs/DESIGN.md#7-producerconsumer와-흐름-제어).
- **No real GMSL camera tested**: the V4L2 backend has run on a real driver, but only with one USB webcam (Logitech C920, raw YUYV 640×480, attached to WSL 2 with usbipd-win). It opened, recorded and came back by itself after the camera was detached and attached again. It ran at only 4.4 fps, so `verify_sync.py` failed its frame rate check; ffmpeg reads the same mode at the same speed. GMSL drivers, the `uyvy` and `nv12` formats and several devices at once have not been tried; expect driver-specific adjustments. See DEVLOG §25.

## 8. Additional features

Not required by the assignment. Each one is added behind an existing interface; see [DESIGN.md §15](docs/DESIGN.md#15-과제-범위를-넘어-추가한-기능).

### Exit codes
`0`: normal end. `1`: could not start (e.g. encoder settings, output folder). `2`: invalid configuration or command line. `3`: some video, sensor or sync log data could not be encoded or saved. `4`: a pipeline thread failed; the collector stopped early and saved what it had recorded.

### Channel recovery
`ChannelSupervisor` reports a channel as down after `health.stallTimeoutMs` without frames (default 500 ms for simulated and file inputs, 3000 ms for V4L2, webcam and network inputs) and calls `reconnect()` with exponential backoff until frames actually resume. Other channels keep recording; the sets just miss that channel. State changes go to `gmsl/<deviceId>/event`, and each channel's state, attempts and downtime appear in status reports.

```bash
scripts/send_command.sh inject_link_failure '{"channel":1,"seconds":2}'
```

### MP4 output
```bash
./build/src/gmsl_collector --container mp4 --output output --duration 10 --no-mqtt --no-status
```
While recording, the file is a fragmented MP4 that gains a complete piece every second; closing a segment turns it into an ordinary MP4. If the collector is killed, the open segment stays as `ch0_seg000000.mp4.part` and plays up to the last piece: rename it to `.mp4`, or give it to ffmpeg or VLC as it is. Unfinished files are not listed in `segments.csv`.

### Disk limits
Over the limit, the oldest segment is deleted on all channels together, so what remains is always a synchronized recording. The newest segment is never deleted. Earlier runs count towards the limit and are deleted first; a run directory disappears with its last segment. Unfinished `.part` files of a crashed run are kept and count towards the limit too; only those without a picture are removed at startup. Other files in the output directory are never touched.

The limits are checked at startup, every second and when a segment closes, so recording resumes by itself after the disk was full. Only `minFreeMB` protects against other programs filling the disk: when it is not met, the oldest recordings go, whoever took the space. Both are off by default.

```json
{ "storage": { "maxTotalMB": 10000, "minFreeMB": 2000 } }
```

### Prometheus and Grafana
```json
{ "metrics": { "enabled": true, "bindAddress": "127.0.0.1", "port": 9100 } }
```

```bash
curl -s http://localhost:9100/metrics
```

```bash
mkdir -p output-docker && HOST_UID=$(id -u) HOST_GID=$(id -g) docker compose --profile monitoring up --build
```

Grafana runs at http://localhost:3000 with the dashboard "GMSL Collector"; Prometheus at http://localhost:9090.

### TLS and authentication
HTTPS status reports work in any build that found libcurl. MQTT over TLS (and HTTPS without libcurl) needs OpenSSL 3 and a separate build option; without it, those settings are rejected at startup.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DGMSL_ENABLE_TLS=ON
```

```json
{
  "mqtt": { "host": "broker.example", "port": 8883, "username": "rig1", "password": "...",
            "tls": { "enabled": true, "caFile": "ca.crt", "certFile": "", "keyFile": "" } },
  "status": { "baseUrl": "https://status.example", "caFile": "ca.crt", "authToken": "..." }
}
```

The status server takes `--auth-token`, `--tls-cert` and `--tls-key` (or `STATUS_AUTH_TOKEN`, `STATUS_TLS_CERT`, `STATUS_TLS_KEY`). Without Docker it listens on `127.0.0.1` unless `--host` says otherwise. `--mqtt-tls-ca ca.crt` makes it reach the broker over TLS.

Web pages may not send it requests, since any page open in a browser on the same machine could otherwise stop the recording. Allow one with `--allow-origin http://host:port`; Docker Compose does this for the Swagger UI.

Secrets, including those in camera URLs, appear as `***` in `config_used.json` and `run_summary.json`.

### Real cameras (V4L2)
```json
{ "video": { "backend": "v4l2", "channels": 4,
             "v4l2Devices": ["/dev/video0", "/dev/video1", "/dev/video2", "/dev/video3"],
             "v4l2PixelFormat": "uyvy" } }
```

Frame sync comes from the deserializer's FSYNC, which its driver must configure. A device missing at startup is retried, so the collector can start before a camera is attached. Tested with one USB webcam, not with a GMSL camera (see [§7](#7-known-limitations)).

### Analysis tools
```bash
python3 scripts/preview_mosaic.py output --segment 0
```

```bash
python3 scripts/align_sensors.py output --max-dt-ms imu0=10
```

`preview_mosaic.py` tiles one segment of every channel into a video; the white boxes move in step, so sync is visible. `align_sensors.py` attaches the nearest sample of each sensor to every frame set.

### Continuous integration
[.github/workflows/ci.yml](.github/workflows/ci.yml) builds with Ubuntu packages and runs all tests, the smoke test, the real broker test, decoding with ffmpeg, a TLS build, ASan and TSan builds, the coverage measurement, and the Docker stack end to end.
