# GMSL 다채널 비디오·센서 수집기 (시뮬레이션)

GMSL 카메라 4채널(2MP, 20~30fps)과 온도·습도·가속도 센서를 하드웨어 없이 시뮬레이션으로 수집하는 C++17 애플리케이션입니다.

- **동기 캡처**: 채널마다 독립 스레드로 비동기 캡처하고, 모든 채널의 캡처 타임스탬프 차이를 **2 ms 이하**로 맞춥니다. 30 fps 4채널 30초 실측 최대 **783 µs**입니다.
- **H.264 인코딩**: libx264를 사용합니다. 정해진 간격마다 파일을 나누고, 분할 경계는 모든 채널이 같은 프레임 세트에서 맞춥니다.
- **센서 수집**: 온도 1 Hz, 습도 1 Hz, 3축 가속도 100 Hz. 영상과 같은 단조 시계를 씁니다.
- **원격 연동**: HTTP POST로 상태를 보고하고(OpenAPI 서버), MQTT로 제어 명령을 받습니다. Docker Compose로 전체를 띄울 수 있습니다.

| 문서 | 내용 |
|---|---|
| [docs/DESIGN.md](docs/DESIGN.md) | 아키텍처, 클래스·시퀀스 다이어그램, 설계 근거, SOLID 적용 |
| [docs/DEVLOG.md](docs/DEVLOG.md) | 문제 해결 과정 (발견한 버그와 원인 분석, 측정 결과) |
| [docs/GOOD_CODE.md](docs/GOOD_CODE.md) | 서술형 답변: "좋은 코드"의 정의 |
| [server/openapi.yaml](server/openapi.yaml) | 상태 보고 API 명세 (spec-first) |

---

## 1. 빌드

### 요구 사항
- Linux(Ubuntu 22.04 기준) 또는 WSL2. 실제 GMSL 타깃(Jetson 등)이 Linux이므로 POSIX 소켓을 사용합니다.
- g++ 9 이상(C++17), CMake 3.20 이상, make
- 선택: `libx264-dev`, `nasm`, `nlohmann-json3-dev`, `libgtest-dev`

시스템에 라이브러리가 없으면 CMake가 고정된 버전을 직접 받아 빌드합니다. root 권한 없이도 빌드할 수 있습니다.

| 의존성 | 우선 사용 | 없을 때 |
|---|---|---|
| libx264 | pkg-config / 시스템 라이브러리 | 고정 커밋(`b35605a`, stable 브랜치)을 소스 빌드. `nasm`이 있으면 어셈블리 최적화 사용 |
| nlohmann/json | `find_package` | v3.11.3 다운로드 |
| cpp-httplib | `find_package` | v0.18.1 다운로드 |
| GoogleTest | `find_package` | v1.15.2 다운로드 |

```bash
sudo apt install build-essential cmake pkg-config libx264-dev nasm nlohmann-json3-dev libgtest-dev   # 선택
```

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
```

```bash
cmake --build build -j
```

> `nasm` 없이 x264를 소스 빌드하면 어셈블리가 빠져 인코딩이 수 배 느려집니다. 이 경우 2MP×4ch 실시간 처리가 어려울 수 있으니 `libx264-dev`나 `nasm` 설치를 권장합니다.

## 2. 실행

```bash
./build/src/gmsl_collector --config config/default.json --duration 30 --no-mqtt --no-status
```

| 주요 옵션 | 설명 |
|---|---|
| `--duration <s>` | N초 후 종료 (0 = Ctrl+C까지) |
| `--channels`, `--resolution WxH`, `--fps` | 채널 수(1~8), 해상도, 프레임률(20~30) |
| `--sync-mode fsync\|freerun` | 공유 트리거(기본) / 센서별 자체 발진기(비교용) |
| `--segment <s>` | 파일 분할 간격 |
| `--status-url`, `--no-status` | HTTP 상태 보고 서버 / 끄기 |
| `--mqtt-host`, `--mqtt-port`, `--no-mqtt` | MQTT 브로커 / 끄기 |
| `--print-config` | 최종 설정을 출력하고 종료 |

설정 파일 키는 모두 선택 사항입니다. 빠진 키는 기본값을 쓰고, 명령행 옵션이 설정 파일보다 우선합니다.

### 출력 구조
```
output/
├── config_used.json            실제 적용된 설정
├── sync_log.csv                세트별 채널 타임스탬프와 skew (동기화 검증의 원본 증거)
├── segments.csv                닫힌 세그먼트 목록 (채널, 인덱스, 프레임 수, 첫·끝 set_id, 키프레임 시작 여부)
├── ch0/ch0_seg000000.h264      Annex-B H.264 (세그먼트마다 SPS/PPS/IDR로 시작)
├── ch0/ch0_seg000000.frames.csv 프레임별 set_id, capture_ts_ns, pts
├── ch1/ … ch3/
├── sensors/imu0_seg000000.csv  timestamp_ns,x,y,z (영상과 같은 시계)
└── run_summary.json            종료 시점 전체 상태 + 동기화 통계
```

### 전체 시스템 (Docker)

```bash
docker compose up --build
```

| 서비스 | 주소 | 역할 |
|---|---|---|
| `status-server` | http://localhost:8080 | OpenAPI 명세를 구현한 상태 수신 서버 |
| `swagger-ui` | http://localhost:8081 | API 문서 / 시험 호출 |
| `mosquitto` | localhost:1883 | MQTT 브로커 |
| `collector` | — | 수집기. `./output-docker`에 기록 |
| `status-mock` (profile `mock`) | http://localhost:4010 | `openapi.yaml`만으로 만든 Prism 목 서버 (계약 확인용) |

MQTT 제어 예시(브로커 컨테이너 사용, 로컬 설치 불필요):

```bash
scripts/send_command.sh set_fps '{"fps":25}'
```

```bash
scripts/send_command.sh stop_recording
```

```bash
curl -s http://localhost:8080/api/v1/devices/gmsl-sim-01/status/latest
```

| 명령 (`gmsl/<deviceId>/cmd`) | 파라미터 | 동작 |
|---|---|---|
| `start_recording` / `stop_recording` | — | 녹화 시작/중지 (캡처·동기화는 계속 동작) |
| `set_fps` | `fps` (20~30) | FSYNC 트리거 주기 변경. 모든 채널에 동시 적용 |
| `set_segment_duration` | `seconds` (1~3600) | 분할 간격 변경 |
| `set_bitrate` | `kbps` (100~50000) | 다음 세그먼트부터 적용 |
| `force_keyframe` | — | 모든 채널이 같은 세트에서 IDR 생성 |
| `report_status` | — | 즉시 HTTP 상태 보고 |
| `ping`, `help` | — | 생존 확인 / 명령 목록 |

모든 명령은 `gmsl/<deviceId>/cmd/ack`로 `{"id","command","ok","message","data"}` 응답을 받습니다. 잘못된 JSON에도 오류 응답을 보냅니다. 연결 상태는 `gmsl/<deviceId>/online`에 retained 메시지로 남고, 비정상 종료 시에는 Last Will로 `"false"`가 게시됩니다.

## 3. 동기화 검증 방법

**판정 기준**: 한 세트(같은 캡처 순간에 속한 4채널 프레임)의 `max(capture_ts) - min(capture_ts) ≤ 2 ms`.
이때 `capture_ts`는 센서 노출 시각이고, 호스트 도착 시각과는 다릅니다. 채널마다 3~15 ms의 전송 지연이 무작위로 붙어서 도착 순서가 매번 바뀌지만, 판정은 노출 시각으로 합니다.

### 방법 A: 한 번에 실행 (서버 + 수집기 + 검증)

```bash
scripts/run_demo.sh
```

### 방법 B: 이미 만들어진 출력 폴더 검증

```bash
python3 scripts/verify_sync.py output --threshold-ms 2
```

```bash
python3 scripts/inspect_h264.py output
```

`verify_sync.py`는 수집기 내부 통계를 쓰지 않고 출력 파일만으로 다시 계산합니다.

1. `sync_log.csv`의 채널별 원시 타임스탬프로 세트마다 skew를 다시 계산해 2 ms 이하인지 확인
2. 로그에 기록된 skew와 재계산 값이 일치하는지 확인
3. 각 `chN/*.frames.csv`의 프레임 타임스탬프가 `sync_log.csv`와 일치하는지 교차 확인
4. 모든 세트가 모든 채널에서 같은 세그먼트 번호에 들어갔는지 확인 (분할 경계 정렬)
5. 모든 세그먼트가 키프레임으로 시작하는지 확인
6. 채널별 프레임 주기와 지터, fps가 20~30 범위인지 확인

### 실측 결과 (WSL2 Ubuntu 22.04, 12코어, 4ch × 1920×1080 × 30 fps, 30초)

`samples/fsync_run/`에 원본 출력이 들어 있습니다.

```
  sets: 901   complete: 899   partial: 2        (partial 2 = 시뮬레이션한 링크 손실 0.05%)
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

**대조 실험 (free-run)**: 트리거 없이 센서마다 자체 발진기로 돌리면(`--sync-mode freerun`) 위상이 제각각이라 완전한 세트가 하나도 만들어지지 않고, 검증이 **FAIL**합니다(`samples/freerun_run/verify_sync.txt`). 즉 2 ms 결과는 우연이 아니라 공유 FSYNC 트리거 설계에서 나오고, 검증 스크립트도 실제로 위반을 잡아낸다는 것을 보여 줍니다. 자세한 분석은 [DESIGN.md §5](docs/DESIGN.md#5-동기화-설계)에 있습니다.

## 4. 테스트

```bash
scripts/run_tests.sh
```

```bash
scripts/run_tests.sh --sanitize
```

| 구분 | 수 | 대상 |
|---|---|---|
| C++ 단위 (`-L unit`) | 66 | 큐, 버퍼 풀, 히스토그램, 동기화 알고리즘(도착 순서 무관성 속성 테스트 포함), 세그먼트 스케줄러, MQTT 코덱(명세 바이트 일치), 명령 파싱·디스패치, 컨트롤러 입력 검증, 센서, x264(SPS/PPS/IDR), 채널 레코더, 상태 보고기(백오프), 설정·CLI |
| C++ 통합 (`-L integration`) | 12 | 전체 파이프라인(파일로 skew·분할·비트스트림 검증), FSYNC/free-run 비교, 지터 2배 여유 확인, HTTP 보고(인프로세스 서버, 서버 다운 시 캡처 영향 없음), MQTT(가짜 브로커와 실제 TCP: 명령·ACK, 재접속·재구독, keep-alive, 실행 중 파이프라인 원격 제어) |
| Python | 5 | 상태 서버 계약 테스트 (`server/test_status_server.py`) |
| Python 스모크 | 26 검사 | 실제 프로세스로 전체 시스템 확인 (`scripts/smoke_test.py`): 상태 서버와 수집기를 별도 프로세스로 띄워 종료 코드, 출력 파일, `verify_sync.py`, `inspect_h264.py`, 서버 수신 보고, `run_summary.json`, 잘못된 설정 거부, SIGINT 정상 종료까지 검사 |

스모크 테스트만 따로 실행할 수도 있습니다(기본 4ch, 1920×1080, 30fps, 8초).

```bash
python3 scripts/smoke_test.py --bin build/src/gmsl_collector
```

C++ 78개는 Release, **AddressSanitizer+UBSan**, **ThreadSanitizer** 빌드에서 모두 통과하고 새니타이저 보고는 0건입니다. GCC 11 TSan의 `condition_variable::wait_for` 오탐과 그 우회 방법은 [DEVLOG §6](docs/DEVLOG.md#6-threadsanitizer가-경고-450개를-냈다-도구-버그-확인과-우회)에 있습니다.

외부 브로커나 서버 없이 `ctest`만으로 모든 테스트가 돕니다. MQTT 통합 테스트는 실제 MQTT 3.1.1 프로토콜을 TCP로 주고받는 인프로세스 브로커(`tests/support/FakeMqttBroker`)를 씁니다.

## 5. 샘플 데이터 (`samples/`)

| 경로 | 내용 |
|---|---|
| `fsync_run/` | 위 실측 결과의 원본: `sync_log.csv`(901세트), `segments.csv`, ch0 첫 세그먼트(`.h264` + `.frames.csv`), 센서 CSV, `run_summary.json`, 검증 결과 |
| `freerun_run/` | 대조 실험 결과 (검증 FAIL) |
| `status_report.json` | 서버가 실제로 받은 `DeviceStatus` 문서 한 건 (Python 계약 테스트 입력) |

## 6. 프로젝트 구조

```
src/
  core/      시계 추상화, BoundedQueue, FrameBufferPool, 히스토그램, 로거
  capture/   FSYNC 트리거, 시뮬레이션 GMSL 카메라, 테스트 패턴
  sync/      FrameSynchronizer(순수 알고리즘), SyncStage(스레드), 모니터, CSV 로거
  codec/     IVideoEncoder, X264Encoder
  storage/   세그먼트 스케줄러, H.264 파일 라이터, 채널 레코더, 디스패처, 매니페스트
  sensor/    센서 인터페이스·시뮬레이터, 샘플러, 레코더
  control/   명령 파싱, 디스패처, 녹화 명령 핸들러 (전송 계층과 무관)
  net/       TCP 소켓, MQTT 코덱·클라이언트, MQTT 제어 채널, HTTP 클라이언트, 상태 보고기
  app/       설정, CLI, RecordingController, StatusAggregator, Application(조립 루트), main
tests/       unit/, integration/, support/(가짜 브로커, NAL 파서)
server/      openapi.yaml, status_server.py, Dockerfile, 계약 테스트
scripts/     verify_sync.py, inspect_h264.py, run_demo.sh, run_tests.sh, send_command.sh
```

## 7. 알려진 제약

- **Linux 전용**: POSIX 소켓을 사용합니다. Windows에서는 WSL2나 Docker로 실행하세요.
- **컨테이너 없이 raw H.264로 저장**: 과제 범위에서 libavformat 의존을 피했습니다. 프레임 정확한 타이밍은 `.frames.csv`에 들어 있습니다. MP4로 감싸려면 예: `ffmpeg -r 30 -i ch0_seg000000.h264 -c copy out.mp4`
- **MQTT 송신은 QoS 0, 수신은 QoS 1**: 명령 ACK는 요청 ID로 짝을 맞추므로, ACK가 유실되면 제어 측이 재요청합니다. 근거는 DESIGN.md §7에 있습니다.
- **Docker 구성 미검증**: 개발 환경(WSL)에 Docker가 없어 compose 전체 기동은 직접 확인하지 못했습니다. 같은 구성 요소(수집기 바이너리, `status_server.py`, MQTT 프로토콜)는 위 테스트와 `run_demo.sh`로 개별 검증했습니다.
