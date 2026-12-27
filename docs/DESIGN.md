# 설계 문서

> 다이어그램은 Mermaid로 작성했습니다. GitHub에서 바로 렌더링됩니다.

## 목차
1. [요구사항과 설계 대응](#1-요구사항과-설계-대응)
2. [아키텍처 개요](#2-아키텍처-개요)
3. [모듈 구조와 의존 방향](#3-모듈-구조와-의존-방향)
4. [클래스 다이어그램](#4-클래스-다이어그램)
5. [동기화 설계](#5-동기화-설계)
6. [시퀀스 다이어그램](#6-시퀀스-다이어그램)
7. [Producer–Consumer와 흐름 제어](#7-producerconsumer와-흐름-제어)
8. [인코딩과 파일 분할](#8-인코딩과-파일-분할)
9. [네트워크: HTTP·MQTT·OpenAPI](#9-네트워크-httpmqttopenapi)
10. [SOLID 적용](#10-solid-적용)
11. [오류 처리와 장애 격리](#11-오류-처리와-장애-격리)
12. [테스트 전략](#12-테스트-전략)
13. [실제 하드웨어로 옮길 때](#13-실제-하드웨어로-옮길-때)
14. [한계와 개선 방향](#14-한계와-개선-방향)
15. [과제 범위를 넘어 추가한 기능](#15-과제-범위를-넘어-추가한-기능)
16. [입력 소스, 저장 스레드, libcurl](#16-입력-소스-저장-스레드-libcurl)

---

## 1. 요구사항과 설계 대응

| 요구사항 | 설계 | 근거 위치 |
|---|---|---|
| 3~4채널 2MP 20~30fps **비동기 캡처** | 채널마다 독립 스레드(`SimulatedGmslCamera`). 프레임마다 3~15 ms 무작위 전송 지연 → 채널 간 도착 순서가 매번 다름 | `capture/` |
| 채널 간 타임스탬프 차이 **≤ 2 ms** | ① 공유 FSYNC 트리거(하드웨어 동기 노출) ② 캡처 시각 기준 그룹핑(`FrameSynchronizer`) ③ 세트마다 skew 측정·판정·기록 ④ 외부 스크립트로 독립 검증 | §5 |
| libx264 H.264 인코딩 | `IVideoEncoder` ← `X264Encoder`(pimpl). 채널당 인코더 스레드 1개 | §8 |
| 정해진 간격마다 파일 분할 | `SegmentScheduler`가 세트 단위로 분할 결정 → 모든 채널이 같은 세트에서 분할. 세그먼트마다 인코더를 새로 열어 SPS/PPS/IDR로 시작 | §8 |
| 온도·습도·가속도 수집 | `SimulatedSensorSource`(`std::mt19937`)를 상속한 센서 3종, EDF 스케줄러 1스레드(`SensorSampler`), 비동기 기록(`SensorRecorder`). 영상과 같은 시계 사용. 센서 파일은 영상 세그먼트 경계(`SegmentTimeline`)에서 나뉘어 같은 번호를 가짐 | `sensor/` |
| 영상 입력 (`IVideoSource`) | 시뮬레이터, V4L2, 녹화 파일(`FileVideoSource`), 웹캠(`WebcamVideoSource`), 네트워크 스트림(`NetworkStreamVideoSource`). 파일·네트워크는 ffmpeg 자식 프로세스로, 웹캠은 OpenCV `VideoCapture`로 읽음 | §16 |
| 센서 입력 (`ISensorSource`) | 난수 시뮬레이터(`SimulatedSensorSource`), CSV 재생(`CsvSensorSource`) | §16 |
| HTTP POST 상태 보고 | `StatusReporter` → `IHttpClient`(libcurl, 없으면 cpp-httplib). 주기 보고 + 즉시 보고 + 지수 백오프 | §9, §16 |
| MQTT 제어 명령 수신 | MQTT 3.1.1 클라이언트 직접 구현(코덱/전송 분리), `CommandDispatcher` + 명령별 핸들러 | §9 |
| OpenAPI 서버 Docker 연동 | spec-first `openapi.yaml` → Python 서버 구현, Swagger UI, Prism 목 서버, compose | §9 |
| 스레드 종료·예외 전파 (`std::future`/`std::promise`) | `StageThread`, 세그먼트 닫기, 재연결 요청 | §16.2 |
| C++17, SOLID, Producer–Consumer | 역할별 클래스 분리, 추상에 의존, 단계 사이를 제한된 큐로 연결 | §7, §10 |
| 유닛·통합 테스트 | C++ 유닛·통합, Python 서버·도구(개수는 README §4), 스모크, 실제 브로커 시험, 새니타이저 빌드 | §12 |

과제 조건에 없지만 추가한 기능(카메라 재연결, MP4, 디스크 관리, Prometheus, TLS, V4L2 등)은 [§15](#15-과제-범위를-넘어-추가한-기능)에 있습니다.

## 2. 아키텍처 개요

### 2.1 데이터 흐름

**영상**: 캡처 → 동기화 → 인코딩 → 저장. 단계마다 스레드가 다르고, 사이는 모두 큐(`BoundedQueue`)로 잇습니다.

```mermaid
flowchart TB
    subgraph Capture["① 캡처: 채널마다 스레드 1개"]
        T["FsyncTriggerGenerator<br/>30 Hz 공유 펄스"]
        C0["ch0"]
        C1["ch1"]
        C2["ch2"]
        C3["ch3"]
        T -. 펄스 .-> C0 & C1 & C2 & C3
    end
    Q1[["캡처 큐 · DropOldest"]]
    C0 & C1 & C2 & C3 --> Q1
    subgraph Sync["② 동기화: 스레드 1개"]
        S["SyncStage → FrameSynchronizer<br/>묶기 · skew 판정"]
        D["RecordingDispatcher<br/>세그먼트 번호 · 녹화 on/off"]
        L["SyncMonitor · SyncCsvLogger<br/>통계 · sync_log_segN.csv"]
        S --> D
        S --> L
    end
    Q1 --> S
    subgraph Encode["③ 인코딩: 채널마다 스레드 1개"]
        R["ChannelRecorder → X264Encoder"]
    end
    D -->|"채널별 큐 · Block"| R
    subgraph Store["④ 저장: 채널마다 스레드 1개"]
        W["AsyncSegmentWriter → SegmentFileWriter<br/>.h264 / .mp4 · .frames.csv · segments.csv"]
    end
    R -->|"채널별 큐 · Block"| W
```

**센서와 원격 통신**

```mermaid
flowchart TB
    SS["SensorSampler<br/>스레드 1개"] -->|큐| SR["SensorRecorder<br/>스레드 1개 · CSV"]
    SS --> SC["SensorSnapshotCache<br/>최신 값"]
    P["영상 파이프라인 통계"] -. 읽기 .-> AG["StatusAggregator"]
    SC -. 읽기 .-> AG
    AG --> RP["StatusReporter"]
    RP -->|"POST /status"| SV[("status-server<br/>OpenAPI")]
    AG -->|"5초마다"| CH["MqttControlChannel"]
    CH -->|"video/status · ack"| BR[("Mosquitto")]
    SV -->|"POST /control → video/control"| BR
    BR -->|명령| CH
    CH --> CD["CommandDispatcher"] --> RC["RecordingController"]
    RC -. 제어 .-> P
```

### 2.2 스레드 모델 (4채널 기준)

| 스레드 | 수 | 역할 | 블로킹 지점 |
|---|---|---|---|
| FSYNC 트리거 | 1 | 주기 펄스 생성 | `sleepUntil(다음 펄스)` |
| 카메라 | 4 | 펄스 대기 → 프레임 생성 → 전송 지연 → push | 트리거 CV, `sleepUntil(도착)` |
| 동기화 | 1 | 프레임 그룹핑·판정, 리스너 호출 | `popFor(2 ms)` |
| 채널 레코더 | 4 | x264 인코딩 | 큐 pop |
| 저장 | 4 | 세그먼트 파일 기록(`AsyncSegmentWriter`) | 큐 pop |
| x264 내부 | 가변 | 슬라이스 스레드 (`encoderThreads`) | — |
| 센서 샘플러 / 레코더 | 1 / 1 | 폴링 / CSV 기록 | CV `wait_for` / 큐 pop |
| 채널 감시 | 1 | 멈춘 채널을 찾아 재연결 (`ChannelSupervisor`) | CV `wait_for(50 ms)` |
| 상태 보고 | 1 | 주기 HTTP POST | CV `wait_for` |
| MQTT 상태 발행 | 1 | `video/status` 주기 발행 (`PeriodicTask`) | CV `wait_for` |
| 용량 확인 (`storage` 상한 설정 시) | 1 | 1초마다 상한 확인, 오래된 세그먼트 삭제 (`PeriodicTask`) | CV `wait_until` |
| MQTT I/O | 1 | 수신·keep-alive·재접속 | `poll(200 ms)` |
| 지표 서버 (`metrics.enabled`) | 1 + 요청 처리 | `GET /metrics` (cpp-httplib) | 소켓 accept |
| main | 1 | 시작·종료·주기 로그 | `sleep_for(100 ms)` |

파일·네트워크 입력을 쓰면 카메라 스레드 대신 채널마다 입력 스레드 1개와 ffmpeg 자식 프로세스 1개가 생깁니다. 웹캠은 입력 스레드에서 OpenCV로 읽습니다(§16.1).

모든 스레드는 소유 객체의 `start()`/`stop()`이 관리하고, 소멸자도 `stop()`을 부릅니다(RAII). 그래서 예외가 나서 스택이 풀려도 스레드가 남지 않습니다.

## 3. 모듈 구조와 의존 방향

```mermaid
flowchart BT
    core["core<br/>Clock · BoundedQueue · FrameBufferPool<br/>Histogram · Logger · MediaTypes"]
    capture --> core
    sync --> core
    capture -. 선택 .-> opencv[(OpenCV)]
    codec --> core
    codec --> x264[(libx264)]
    storage --> sync
    storage -->|IVideoEncoder| codec
    storage --> core
    sensor --> storage
    control["control<br/>(전송 계층 무관)"] --> json[(nlohmann_json)]
    net --> control
    net --> core
    net --> httplib[(cpp-httplib)]
    net -. 선택 .-> curl[(libcurl)]
    net -. 선택 .-> ssl[(OpenSSL)]
    app["app (조립 루트)"] --> capture & sync & codec & storage & sensor & control & net
```

- 모듈마다 정적 라이브러리를 하나씩 둡니다(`src/CMakeLists.txt`의 `gmsl_module`). 의존은 위쪽(추상)으로만 향하고 순환이 없습니다.
- **구현체를 고르는 곳은 `app/Application.cpp`(조립 루트)** 입니다. 파이프라인의 각 단계는 인터페이스(`IVideoSource`, `IVideoEncoder`, `ISegmentWriter`, `ISensorSource`, `IHttpClient`, `IRecordingControl`, `IStatusProvider`, `ISyncedSetListener`)에만 의존합니다. 예외가 하나 있습니다. 파일·웹캠·네트워크 소스는 자기가 쓸 `IVideoDevice`(ffmpeg 또는 OpenCV)를 직접 만들고, 테스트는 생성자로 가짜 장치를 넣습니다.
- `control`은 MQTT를 모릅니다. 명령이 HTTP나 CLI로 들어와도 같은 `CommandDispatcher`를 그대로 씁니다.
- 서드파티 헤더는 그것을 감싸는 `.cpp`에만 포함됩니다(pimpl): x264는 `X264Encoder.cpp`, OpenCV는 `OpenCvVideoDevice.cpp`, libcurl은 `CurlHttpClient.cpp`, OpenSSL은 `TlsStream.cpp`, httplib은 `HttpClient.cpp`와 `MetricsServer.cpp`. nlohmann/json만 상태·명령 문서의 자료형이라 헤더에도 나옵니다.

## 4. 클래스 다이어그램

한 장에 모두 담으면 읽기 어려워 역할별로 나눴습니다. 여러 그림에 나오는 클래스는 자세한 멤버를 한 곳에만 적습니다.

### 4.1 영상 입력 (`IVideoSource`)

```mermaid
classDiagram
    direction TB
    class IVideoSource {
        <<interface>>
        +start(IFrameSink)
        +stop()
        +setFrameRate(fps)
        +reconnect() bool
        +cancelReconnect()
        +stats() CameraStats
        +finished() bool
    }
    class SimulatedGmslCamera
    class FileVideoSource
    class LiveVideoSource {
        <<abstract>>
    }
    class DeviceCamera {
        캡처 스레드 · 재연결 · 색 변환
    }
    class WebcamVideoSource
    class NetworkStreamVideoSource
    IVideoSource <|.. SimulatedGmslCamera
    IVideoSource <|.. FileVideoSource
    IVideoSource <|.. LiveVideoSource
    IVideoSource <|.. DeviceCamera
    LiveVideoSource <|-- WebcamVideoSource
    LiveVideoSource <|-- NetworkStreamVideoSource
    LiveVideoSource *-- DeviceCamera
```

프레임을 실제로 읽는 부분은 `IVideoDevice` 뒤로 한 번 더 나눴습니다. 그래서 스레드와 재연결 코드(`DeviceCamera`)를 V4L2, 웹캠, 네트워크 스트림이 함께 씁니다.

```mermaid
classDiagram
    direction TB
    class IVideoDevice {
        <<interface>>
        +open()
        +next(buffer, timeoutMs) WaitResult
        +release(index)
        +close()
    }
    class ITriggerSource {
        <<interface>>
        +waitNext(lastSeen) optional~TriggerEvent~
    }
    class V4l2Device
    class OpenCvVideoDevice {
        cv VideoCapture
    }
    class FfmpegVideoDevice {
        ffmpeg 자식 프로세스
    }
    class FsyncTriggerGenerator {
        +start()
        +stop()
        +setFrameRate(fps)
    }
    DeviceCamera *-- IVideoDevice
    FileVideoSource *-- IVideoDevice
    FileVideoSource --> ITriggerSource
    SimulatedGmslCamera --> ITriggerSource
    IVideoDevice <|.. V4l2Device
    IVideoDevice <|.. OpenCvVideoDevice
    IVideoDevice <|.. FfmpegVideoDevice
    ITriggerSource <|.. FsyncTriggerGenerator
```

| `video.backend` | 소스 | 장치 | 캡처 시각 |
|---|---|---|---|
| `simulated` (기본) | `SimulatedGmslCamera` | 없음 (테스트 패턴) | 펄스 + 센서별 오차 |
| `file` | `FileVideoSource` | `FfmpegVideoDevice` | 펄스 |
| `webcam` | `WebcamVideoSource` | `OpenCvVideoDevice` | 드라이버 |
| `network` | `NetworkStreamVideoSource` | `FfmpegVideoDevice` | 도착 |
| `v4l2` | `DeviceCamera` | `V4l2Device` | 드라이버 |

### 4.2 센서 (`ISensorSource`)

```mermaid
classDiagram
    direction TB
    class ISensorSource {
        <<interface>>
        +descriptor() SensorDescriptor
        +read(now) SensorSample
    }
    class CsvSensorSource {
        CSV 재생
    }
    class SimulatedSensorSource {
        <<abstract>>
        -rng_ mt19937
        #measure(now) vector~double~
        #noise(stddev) double
    }
    class SimulatedTemperatureSensor
    class SimulatedHumiditySensor
    class SimulatedAccelerometer
    ISensorSource <|.. CsvSensorSource
    ISensorSource <|.. SimulatedSensorSource
    SimulatedSensorSource <|-- SimulatedTemperatureSensor
    SimulatedSensorSource <|-- SimulatedHumiditySensor
    SimulatedSensorSource <|-- SimulatedAccelerometer
    class SensorSampler {
        +addSensor(ISensorSource)
        +addSink(ISensorSampleSink)
    }
    class ISensorSampleSink {
        <<interface>>
        +onSample(SensorSample)
    }
    SensorSampler *-- "*" ISensorSource
    SensorSampler --> "*" ISensorSampleSink
    ISensorSampleSink <|.. SensorRecorder
    ISensorSampleSink <|.. SensorSnapshotCache
    SensorRecorder --> SegmentTimeline : 영상과 같은 경계
```

### 4.3 동기화

```mermaid
classDiagram
    direction TB
    class IFrameSink {
        <<interface>>
        +onFrame(VideoFrame)
    }
    class SyncStage {
        -input_ BoundedQueue~VideoFrame~
        +addListener(ISyncedSetListener)
        +finished() shared_future~void~
    }
    class FrameSynchronizer {
        +push(VideoFrame) PushOutcome
        +poll(now) vector~SyncedFrameSet~
        +flush() vector~SyncedFrameSet~
    }
    class StageThread {
        예외를 future로 전달
    }
    class ISyncedSetListener {
        <<interface>>
        +onSyncedSet(SyncedFrameSet)
    }
    class SyncMonitor {
        +snapshot() SyncReport
    }
    class SyncCsvLogger
    class RecordingDispatcher
    IVideoSource ..> IFrameSink : 프레임 전달
    IFrameSink <|.. SyncStage
    SyncStage *-- FrameSynchronizer
    SyncStage *-- StageThread
    SyncStage --> "*" ISyncedSetListener
    ISyncedSetListener <|.. RecordingDispatcher
    ISyncedSetListener <|.. SyncMonitor
    ISyncedSetListener <|.. SyncCsvLogger
```

`SyncMonitor::snapshot()`이 과제의 "동기화 여부 확인 API"입니다. 상태 보고의 `sync_status`도 이 값으로 만듭니다.

### 4.4 인코딩과 저장

```mermaid
classDiagram
    direction TB
    class RecordingDispatcher {
        +setRecording(bool)
        +requestKeyframe()
        +dropSetsAbove(maxSkew)
    }
    class SegmentScheduler {
        +assign(ts) Assignment
        +setDuration(ns)
    }
    class ChannelRecorder {
        인코딩 스레드
        -queue_ BoundedQueue~EncodeJob~
        +submit(EncodeJob)
    }
    class IVideoEncoder {
        <<interface>>
        +open(EncoderSettings)
        +encode(frame, forceIdr) vector~EncodedPacket~
        +flush() vector~EncodedPacket~
    }
    class ISegmentWriter {
        <<interface>>
        +open(SegmentInfo)
        +write(packet, FrameRecord)
        +close()
    }
    class AsyncSegmentWriter {
        저장 스레드
        -queue_ BoundedQueue~Op~
    }
    class SegmentFileWriter {
        <<abstract>>
        .part로 쓰고 닫을 때 rename
    }
    RecordingDispatcher --> SegmentScheduler
    RecordingDispatcher --> "N" ChannelRecorder
    ChannelRecorder *-- IVideoEncoder
    ChannelRecorder *-- ISegmentWriter
    IVideoEncoder <|.. X264Encoder
    ISegmentWriter <|.. AsyncSegmentWriter
    ISegmentWriter <|.. SegmentFileWriter
    AsyncSegmentWriter *-- ISegmentWriter : 저장 스레드에서 호출
    SegmentFileWriter <|-- H264SegmentFileWriter
    SegmentFileWriter <|-- Mp4SegmentFileWriter
    SegmentFileWriter --> SegmentManifest
```

### 4.5 제어

```mermaid
classDiagram
    direction TB
    class MqttControlChannel {
        명령 → dispatch → ack
        +publishStatus(json)
        +refuseCommands()
    }
    class CommandDispatcher {
        +registerHandler(name, handler)
        +dispatch(ControlCommand) CommandResult
    }
    class ICommandHandler {
        <<interface>>
        +execute(params) CommandResult
    }
    class IRecordingControl {
        <<interface>>
        +startRecording()
        +stopRecording()
        +setFrameRate(fps) string
        +setSegmentDuration(s) string
        +setBitrate(kbps) string
    }
    class RecordingController {
        입력 범위 검증
    }
    MqttControlChannel --> CommandDispatcher
    CommandDispatcher *-- "*" ICommandHandler
    ICommandHandler <|.. StartRecording
    ICommandHandler <|.. StopRecording
    ICommandHandler <|.. NumericSetter
    StartRecording --> IRecordingControl
    StopRecording --> IRecordingControl
    NumericSetter --> IRecordingControl
    IRecordingControl <|.. RecordingController
```

`ForceKeyframe`, `ReportStatus`, `Ping`, `Help`, `InjectLinkFailure`도 같은 방식의 `ICommandHandler`입니다.

### 4.6 네트워크

```mermaid
classDiagram
    direction TB
    class IStatusProvider {
        <<interface>>
        +collectStatus() json
    }
    class StatusReporter {
        주기 보고 · 지수 백오프
        +requestImmediateReport()
    }
    class IHttpClient {
        <<interface>>
        +postJson(path, body) HttpResponse
    }
    class CurlHttpClient {
        libcurl · 기본
    }
    class HttpLibClient {
        libcurl 없이 빌드할 때
    }
    IStatusProvider <|.. StatusAggregator
    StatusReporter --> IStatusProvider
    StatusReporter --> IHttpClient
    IHttpClient <|.. CurlHttpClient
    IHttpClient <|.. HttpLibClient
    class MqttClient {
        재접속 · keep-alive
        +subscribe(topic)
        +publish(topic, payload, retain) bool
    }
    class MqttCodec {
        순수 함수
    }
    class IByteStream {
        <<interface>>
    }
    MqttControlChannel --> MqttClient
    MqttClient ..> MqttCodec
    MqttClient *-- IByteStream
    IByteStream <|.. TcpSocket
    IByteStream <|.. TlsStream
```

이 객체들을 만들고 연결하며 시작·종료 순서를 정하는 곳은 `Application`입니다(§6.3).

## 5. 동기화 설계

### 5.1 무엇을 "동기"로 정의했는가

프레임마다 타임스탬프를 두 개 둡니다.

| 필드 | 의미 | 용도 |
|---|---|---|
| `captureTsNs` | 센서가 노출을 시작한 시각 (SOF, serializer 기준) | **동기 판정 기준** |
| `arrivalTsNs` | 호스트가 프레임을 받은 시각 | 지연 분석. 동기 판정에는 쓰지 않음 |

과제의 "채널 간 타임스탬프 차이"는 **같은 순간을 찍었느냐**의 문제이므로 노출 시각으로 판정합니다. 도착 시각은 링크·ISP·스케줄링에 따라 채널마다 3~15 ms씩 다르게 흔들리므로, 이걸로 맞추면 2 ms는 원리적으로 불가능합니다. 시뮬레이터는 이 차이를 일부러 재현합니다.

### 5.2 왜 소프트웨어가 아니라 FSYNC인가

동기화는 두 층으로 나눠야 합니다.

1. **노출 정렬 (하드웨어)**: 센서들이 실제로 같은 순간에 노출해야 합니다. 소프트웨어는 이미 찍힌 프레임의 시각을 바꿀 수 없습니다. 실제 GMSL 시스템에서는 deserializer(예: MAX96712)가 FSYNC 펄스를 만들어 GMSL 역방향 채널로 각 serializer(MAX9295)의 GPIO에 전달하고, 센서가 이 펄스로 노출을 시작합니다. `FsyncTriggerGenerator`가 이 역할을 시뮬레이션합니다.
2. **프레임 묶기 (소프트웨어)**: 비동기로 도착한 프레임 중 같은 펄스에 속한 것끼리 정확히 묶고, 빠진 프레임을 처리하고, 결과를 측정·기록합니다. `FrameSynchronizer`가 담당합니다.

free-run 모드(센서별 발진기, ±50 ppm, 무작위 전원 투입 위상)를 대조군으로 남겨 두었습니다. 같은 소프트웨어로도 free-run에서는 2 ms를 맞출 수 없음을 테스트(`SyncModeIntegration.FreeRunCannotMeetTheRequirement`)와 샘플(`samples/freerun_run`)로 보입니다. 소프트웨어로 "가장 가까운 프레임 고르기"를 해도 오차가 최대 반 주기(16.7 ms)까지 나고, 발진기 오차 때문에 위상이 계속 흘러갑니다.

### 5.3 오차 예산 (시뮬레이션 모델)

| 요인 | 모델 | 최대 기여 |
|---|---|---|
| 센서별 고정 트리거→노출 지연 | 채널당 U(0, 300 µs) 고정 | 300 µs |
| 프레임별 노출 시작 지터 | N(0, 150 µs), ±4σ에서 절단 | 채널 간 최대 1200 µs |
| **이론상 최악** | | **1500 µs < 2000 µs** |
| 실측 (30초, 899 세트) | | 평균 322 · p99 694 · **최대 783 µs** |

모델 안에서는 구조적으로 2 ms를 넘을 수 없습니다. 지터를 2배(σ=300 µs)로 키운 통합 테스트(`FsyncHasMarginUnderDoubleJitter`)로 여유가 있다는 것도 확인합니다.

### 5.4 그룹핑 알고리즘 (`FrameSynchronizer`)

스레드도 시계도 없는 **순수 알고리즘 클래스**입니다. 스레드는 `SyncStage`가 맡습니다. 이렇게 나눴기 때문에 알고리즘을 결정적으로 철저히 테스트할 수 있습니다.

```
상태: 채널별 대기 큐(캡처 시각 오름차순)
poll(now):
  반복:
    e     = 모든 채널 큐 머리 중 가장 이른 capture_ts
    limit = e + matchWindow                      (기본 10 ms)
    cluster = 머리가 limit 이하인 채널들
    cluster 밖 채널 c에 대해:
       큐가 비어 있지 않음 → c의 다음 프레임은 더 늦은 순간 → 이 순간 c는 확실히 결측 (기다릴 필요 없음)
       큐가 비어 있음      → 아직 도착 중일 수 있음
    "도착 중일 수 있는" 채널이 있고 now - e < maxWait(100 ms) 이면 → 대기 (break)
    아니면 cluster를 세트로 내보냄:
       skew = max - min,  complete = (모든 채널 존재),  withinSpec = complete && skew ≤ 2 ms
       watermark = limit
push(frame):
  frame.ts ≤ watermark          → RejectedLate      (이미 내보낸 순간; 결측으로 처리됨)
  frame.ts ≤ 같은 채널 마지막 ts  → RejectedOutOfOrder
```

**파라미터를 고른 근거**

- `matchWindow`(10 ms)와 `maxSkew`(2 ms)를 분리했습니다. 윈도를 2 ms로 잡으면 2.5 ms 어긋난 프레임이 다른 세트로 쪼개져 **위반이 측정조차 되지 않고 숨습니다**. 넉넉한 윈도로 묶은 다음 2 ms로 판정해야 위반이 `outOfSpecSets`에 드러납니다.
- `matchWindow < 주기/2`를 설정 검증에서 강제합니다(30 fps면 < 16.7 ms). 그래야 한 윈도에 같은 채널 프레임이 두 장 들어올 수 없습니다.
- `maxWait`(100 ms)는 최대 전송 지연(15 ms)보다 커야 합니다. 이것도 설정 검증에서 강제합니다. 이 값은 "결측 판정까지의 지연"과 "늦게 도착한 프레임을 살릴 확률" 사이의 트레이드오프입니다.
- **결측을 빨리 판정**합니다. 빠진 채널 큐에 이미 다음 프레임이 있으면 기다리지 않고 바로 부분 세트를 내보냅니다. 그래서 링크 손실이 있어도 파이프라인 지연이 maxWait만큼 늘지 않습니다.

**타임스탬프 검증과 인코딩의 순서**: 프레임은 `FrameSynchronizer`가 세트로 묶어 skew를 판정한 다음에만 인코더로 갑니다. 판정하지 않은 프레임이 인코딩되는 경로는 없습니다. 2 ms를 넘은 세트를 어떻게 할지는 설정입니다.

| `sync.dropOutOfSpec` | 동작 | 고르는 경우 |
|---|---|---|
| `false` (기본) | 녹화하고 위반으로 기록(`outOfSpecSets`, 동기화 로그) | 버린 영상은 되돌릴 수 없지만, 위반 기록이 있으면 나중에 골라낼 수 있습니다. 채널 하나의 타임스탬프가 어긋났을 때 정상인 나머지 채널까지 잃지도 않습니다. |
| `true` | 모든 채널에서 그 세트를 빼고 `skippedSets`로 셈 | 저장된 영상에 2 ms를 넘는 세트가 하나도 없어야 할 때 |

빼는 것은 프레임뿐이고 세그먼트 배정은 그대로 합니다. 그래야 위반이 계속되는 동안에도 센서와 동기화 로그 파일이 정해진 간격마다 나뉩니다.

**알고리즘 속성 테스트**: 프레임마다 무작위 지연(3~15 ms)을 붙여 도착 순서를 10가지로 섞고, `SyncStage`와 똑같이 도착 시각으로 `poll`을 불러도 결과 세트가 모두 같아야 합니다(`ResultIndependentOfArrivalInterleaving`).

### 5.5 검증의 독립성

상태 보고의 `sync_status`는 실행 전체 누적이 아니라 **최근 300세트(30 fps에서 10초)** 기준입니다. 누적 최댓값을 쓰면 시작 직후 한 번 튄 세트 때문에 그 실행이 끝날 때까지 "동기 안 됨"으로 남기 때문입니다. `max_offset_ms`는 이 창에서 완전한 세트의 최대 skew이고, `locked`는 다음 두 조건을 모두 만족할 때 참입니다.

- 창의 절반 이상이 완전한 세트 (채널 하나가 끊기면 false)
- 창 안의 완전한 세트가 모두 2 ms 이내

누적 통계(`sync.maxSkewUs`, `outOfSpecSets` 등)는 그대로 `sync`에 남겨 두었습니다.

수집기 내부 통계(`SyncMonitor`)와 별개로, `scripts/verify_sync.py`가 **출력 파일만으로** skew를 다시 계산하고, 동기화 로그와 각 채널 `.frames.csv`가 서로 맞는지 교차 확인합니다. 측정 코드에 버그가 있어도 검증까지 같이 속지 않게 하려는 것입니다.

## 6. 시퀀스 다이어그램

### 6.1 프레임 한 세트의 일생

**캡처에서 동기화까지** (채널은 둘만 그렸습니다)

```mermaid
sequenceDiagram
    autonumber
    participant T as FsyncTrigger
    participant C0 as Camera ch0
    participant C1 as Camera ch1
    participant Q as 캡처 큐
    participant S as SyncStage

    T-->>C0: 펄스 k
    T-->>C1: 펄스 k
    C0->>C0: 캡처 시각 =<br/>펄스 + 오차
    C1->>C1: 캡처 시각 =<br/>펄스 + 오차
    Note over C0,C1: 전송 지연 3~15 ms<br/>(채널·프레임마다 다름)
    C1->>Q: push (먼저 올 수도 있음)
    C0->>Q: push
    Q->>S: popFor(2 ms)
    S->>S: 묶기 → skew 판정
```

**동기화에서 저장까지** (채널 하나)

```mermaid
sequenceDiagram
    autonumber
    participant S as SyncStage
    participant D as Recording<br/>Dispatcher
    participant R as ChannelRecorder<br/>(인코딩 스레드)
    participant W as AsyncSegmentWriter<br/>(저장 스레드)
    participant F as 세그먼트 파일

    S->>D: onSyncedSet(세트 k)
    D->>D: SegmentScheduler.assign<br/>→ 세그먼트 n
    D->>R: submit(프레임, k, n)
    R->>R: n이 바뀌면 인코더를<br/>새로 열어 IDR로 시작
    R->>R: x264 인코딩
    R->>W: write (큐에 넣고 반환)
    W->>F: 파일에 쓰기
    Note over R,W: 세그먼트가 끝나면 close()가<br/>저장 완료를 future로 기다림
```

### 6.2 MQTT 명령 처리 (`set_fps`)

```mermaid
sequenceDiagram
    autonumber
    participant B as MQTT broker
    participant CH as MqttControl<br/>Channel
    participant D as Command<br/>Dispatcher
    participant RC as Recording<br/>Controller
    participant P as 트리거 ·<br/>레코더

    B->>CH: {"id":"r1","command":"set_fps",<br/>"params":{"fps":25}}
    CH->>CH: 파싱 (실패하면<br/>오류 ack)
    CH->>D: dispatch
    D->>RC: NumericSetter →<br/>setFrameRate(25)
    RC->>RC: 범위 검사<br/>20~30
    RC->>P: 새 fps
    Note over P: 트리거: 다음 펄스부터<br/>모든 채널 동시 적용<br/>인코더: 다음 세그먼트부터
    RC-->>D: 성공 또는 사유
    D-->>CH: CommandResult
    CH->>B: ack {"id":"r1","ok":true}
```

수신은 `mqtt::Client`의 I/O 스레드에서 일어나고, 핸들러의 예외도 `CommandDispatcher`가 실패 결과로 바꿔 ack로 보냅니다.

### 6.3 시작·종료 순서

```mermaid
sequenceDiagram
    participant A as Application
    participant R as ChannelRecorders
    participant S as SyncStage
    participant C as Cameras
    participant T as Trigger
    participant N as Sensors / Reporter / MQTT

    Note over A: start(): 소비자 먼저
    A->>R: start()
    A->>S: start()
    A->>C: start(syncStage)  (펄스 대기 상태로 진입)
    A->>T: start()
    A->>N: start()

    Note over A: stop(): 생산자 먼저, 그다음 하류로 drain
    A->>N: MQTT 명령 거절 시작 (연결은 유지)
    A->>T: stop() → 대기 중인 카메라 해제
    A->>C: stop() / join
    A->>S: stop() → 남은 프레임 처리<br/>→ flush (부분 세트까지)
    A->>R: stop() → 큐와 저장 스레드를 비우고<br/>마지막 세그먼트 close (.part → rename)
    A->>N: 센서 stop → 최종 상태("idle")를 MQTT로 발행,<br/>MQTT 연결 종료 → HTTP 최종 보고<br/>→ run_summary.json
```

종료 순서를 이렇게 정했기 때문에 **큐에 남은 프레임을 하나도 버리지 않습니다**. `BoundedQueue::close()`는 소비자를 깨우지만, 소비자는 남은 항목을 다 꺼낸 다음에야 `nullopt`를 받습니다.

### 6.4 상태 보고와 백오프

```mermaid
sequenceDiagram
    participant RP as StatusReporter
    participant AG as StatusAggregator
    participant H as IHttpClient<br/>(CurlHttpClient)
    participant SV as status-server

    Note over RP: 시작 1초 뒤 첫 보고 (서버가 장치를 바로 알게)
    loop 매 interval 20~30 s (실패 시 interval × 2^n, 최대 30 s)
        RP->>AG: collectStatus()
        AG-->>RP: DeviceStatus JSON (fps·kbps는 직전 스냅샷과의 차분)
        RP->>H: POST /status
        alt 2xx
            H-->>RP: 201 → 연속 실패 0으로 초기화
        else 연결 실패 / 5xx
            H-->>RP: 오류 → 연속 실패 첫 회만 WARN 로그, 지연 2배
        end
    end
    Note over RP: report_status 명령 → CV notify로 즉시 보고
```

## 7. Producer–Consumer와 흐름 제어

큐마다 넘침 정책을 **의도적으로 다르게** 정했습니다.

| 큐 | 생산자 → 소비자 | 정책 | 이유 |
|---|---|---|---|
| 캡처 → 동기화 | 카메라 N → SyncStage 1 (MPSC) | **DropOldest** (64) | 센서는 멈출 수 없습니다. 하류가 밀리면 가장 오래된 프레임을 버리는 게 실시간 시스템에서 맞는 선택입니다. 버린 수는 `inputDropped`로 셉니다. |
| 디스패처 → 레코더 | 동기화 1 → 채널 레코더 1 (SPSC×N) | **Block** (30) | 동기화 이후에는 손실이 없어야 합니다. 여기서 프레임을 버리면 채널마다 세그먼트 내용이 달라집니다. 과부하는 위쪽 캡처 큐의 드롭으로 나타납니다. |
| 인코더 → 저장 | 채널 레코더 1 → 저장 스레드 1 (SPSC×N) | **Block** (64) | 인코딩된 패킷도 잃으면 안 됩니다. 디스크가 계속 느리면 채널이 느려지고, 그 압력이 위로 전달되어 캡처 큐의 드롭으로 나타납니다. |
| 센서 샘플 | 샘플러 → 레코더 | DropOldest (4096) | 디스크가 느려도 샘플러 타이밍이 흔들리지 않게 합니다. |

- 블로킹 큐가 차면 동기화 스레드가 멈추고, 그 압력이 캡처 큐까지 전달되어 거기서 오래된 프레임이 버려집니다(`inputDropped`).
- **한 채널만 계속 느려도 네 채널이 모두 영향을 받습니다.** 그 채널의 큐가 차면 동기화 스레드가 기다리기 때문입니다. 느린 채널만 프레임을 버리면 나머지는 온전하지만 채널마다 저장된 세트가 달라집니다. 동기화된 녹화가 목적이므로 모든 채널이 같은 세트를 갖는 쪽을 택했습니다. 잠깐 느려지는 것은 큐(30 fps에서 약 1초)가 흡수합니다. 인코딩·저장 **오류**는 다릅니다. 해당 채널만 새 파일로 넘어가고 다른 채널은 기다리지 않습니다(§11).
- 프레임이 사라지는 지점마다 따로 집계합니다: 카메라 스레드가 펄스를 8개 넘게 놓침(`triggersMissed`), 링크 손실(`framesLost`), 과부하에 따른 캡처 큐 드롭(`inputDropped`), maxWait보다 늦게 도착(`lateFrames`).
- 동기화 스레드는 큐에 쌓인 프레임을 **전부 꺼낸 뒤** 시간 초과를 판정합니다. 한 장씩 꺼내며 판정하던 처음 구현은 과부하 뒤에 멀쩡한 프레임을 "늦었다"며 대량으로 버렸습니다(DEVLOG §9.1).
- 메모리 상한은 `(64 + 30×N + 여유)` 프레임입니다. 2MP I420(3.1 MB) 기준 최악 약 600 MB이고, `FrameBufferPool`이 보관 개수 상한(`maxRetained`)을 둡니다.
- `FrameBufferPool`이 없으면 4ch×30fps에서 초당 약 370 MB를 할당·해제합니다. 버퍼는 `shared_ptr`과 커스텀 deleter로 마지막 사용자가 놓는 순간 풀에 돌아가고, 풀이 먼저 사라지면 그냥 해제됩니다(`weak_ptr`). 프레임 복사는 포인터 복사뿐입니다.

## 8. 인코딩과 파일 분할

| 결정 | 이유 |
|---|---|
| 채널당 인코더 스레드 1개 | H.264 스트림은 본질적으로 순차 처리이고 채널끼리는 독립입니다. 병렬성은 채널 수와 x264 슬라이스 스레드로 얻습니다. |
| `ultrafast` + `zerolatency`, ABR + VBV(1 s) | 2MP×4 실시간. 세그먼트 크기를 예측할 수 있습니다. 실측 평균 인코딩 약 7.6 ms/프레임(33 ms 예산, `samples/fsync_run/run_summary.json`의 `avgEncodeMs`). |
| **CFR 입력 (`b_vfr_input = 0`)** | VFR로 두면 x264가 다음 프레임 pts를 보고 현재 프레임 길이를 정하려고 **1프레임 지연**이 생겼습니다. `zerolatency`의 의도와 맞지 않아 CFR로 바꾸고 pts만 캡처 시각으로 넘깁니다. 자세한 경위는 DEVLOG §3에 있습니다. |
| **세그먼트마다 인코더 재생성** | 모든 세그먼트가 SPS/PPS + IDR로 시작해서 단독으로 디코딩됩니다. 비트레이트·fps 변경도 같은 경계에서 자연스럽게 적용됩니다. 재생성 비용은 세그먼트당 수 ms입니다. |
| `b_repeat_headers = 1` | 세그먼트 중간 IDR(1초 간격)에도 SPS/PPS가 들어가 아무 IDR에서나 재생을 시작할 수 있습니다. |
| **분할 결정은 세트 단위로 한 곳에서** | `SegmentScheduler`를 동기화 스레드에서 세트마다 한 번 부르고, 결과(세그먼트 번호)를 모든 채널 작업에 찍습니다. 채널마다 따로 시간을 재면 경계가 프레임 단위로 어긋납니다. `verify_sync.py`가 "0 sets split across segment boundaries"로 확인합니다. |
| 세그먼트 번호는 재시작해도 증가만 함 | 녹화를 중지했다가 다시 시작해도 기존 파일을 덮어쓰지 않습니다. |
| `.part`로 쓰고 닫을 때 rename | 기록 중인 파일을 완성된 세그먼트로 오인하지 않습니다(업로더 등 외부 소비자 보호). 쓰기나 닫기(MP4 인덱스 기록)가 실패한 세그먼트는 rename하지 않습니다. |
| 시작할 때마다 새 폴더(`run_<UTC 시각>`)에 저장 | 다시 켜도 이전 녹화를 덮어쓰지 않습니다. 출력 폴더는 잠가서 수집기 두 대가 서로의 파일을 지우지 못하게 합니다. |
| `segments.csv` 매니페스트는 줄마다 flush | 프로세스가 죽어도 이미 닫힌 세그먼트 목록은 남습니다. 버퍼 없이 한 행을 한 번에 쓰고, 실패한 행(디스크 부족)은 보관했다가 다음 행과 함께 씁니다. 실패한 스트림을 그대로 두면 이후 행이 모두 조용히 버려지기 때문입니다. |
| 센서·동기화 로그는 행마다 바로 저장(`CsvFile`) | 버퍼에 두면 1초에 한 행인 센서는 몇 분치를 잃습니다. 초당 약 130행이라 비용은 작습니다. 다 쓰지 못한 행은 잘라내고 다음 행부터 다시 시도하므로 반쪽 행이 남지 않습니다. 잃은 행은 세어서 종료 코드 3으로 알립니다. |
| 동기화 로그도 같은 경계에서 분리 (`sync/sync_log_segN.csv`) | 명세의 "모든 데이터는 설정된 간격마다 새 파일"을 따릅니다. 세그먼트 번호를 정하는 `RecordingDispatcher`를 먼저 부르고 로거가 그 번호를 받아 쓰므로, 로그 N에는 영상 세그먼트 N의 세트만 들어갑니다. 보관 정리도 영상·센서와 함께 지웁니다. 녹화를 멈춘 동안의 세트는 저장하지 않고 상태 통계에만 셉니다. `segments.csv`는 데이터가 아니라 나뉜 파일들의 목록이라 실행당 하나입니다. |
| `.frames.csv` + 형식 선택(`video.container`) | 기본은 raw `.h264`, 선택하면 MP4입니다(§15.2). 어느 쪽이든 프레임별 캡처 시각은 `.frames.csv`에 남습니다. |

## 9. 네트워크: HTTP·MQTT·OpenAPI

### 9.1 역할 분리
- **HTTP POST(장치 → 서버)**: `POST /status`로 보내는 주기적인 상태 보고. 어느 장치인지는 본문의 `deviceId`로 구분합니다. 이 값은 서버의 저장 파일 이름이 되므로 서버가 형식을 검사합니다. 경로에 장치를 적는 `POST /api/v1/devices/{id}/status`도 같은 처리로 남겨 두었습니다. 상태는 멱등이고 마지막 값이 중요한 데이터입니다. 과제 요구대로 간격은 20~30초(기본 20초)이고, 이 범위 밖의 설정은 시작할 때 거부합니다. 실패 뒤 백오프도 30초를 넘지 않습니다. 테스트처럼 빨리 보고해야 할 때만 `status.allowShortInterval`을 켜서 30초 미만을 허용합니다. 보고에는 이번 실행에서 저장한 파일 목록(`storage.files`, 최근 `채널 수 × 8`개)도 들어 있습니다. 전체 목록은 `segments.csv`에 있으므로 보고가 실행 시간에 비례해 커지지 않도록 개수를 제한했습니다.
- **MQTT(서버 → 장치)**: 제어. 장치는 바깥으로 연결만 맺으므로 NAT나 방화벽 뒤에서도 동작하고, 장치에 서버 포트를 열 필요가 없습니다. `online` 토픽(retained + Last Will)으로 연결 상태를 브로커가 대신 알려 줍니다.
- **MQTT 공용 토픽(과제 명세)**: 과제가 이름을 정한 `video/control`(구독)과 `video/status`(발행)도 둡니다. `video/control`은 `start`/`stop` 같은 단어 하나나 명령 JSON을 받고, ack는 `video/control/ack`로 보냅니다. `video/status`에는 HTTP 보고와 같은 문서를 5초마다(`mqtt.statusIntervalSec`) retained로 발행하므로, 새로 구독한 쪽도 바로 마지막 상태를 받습니다. `POST /control`도 `video/control`로 발행합니다. 이 토픽은 모든 수집기가 함께 받으므로 메시지에 `deviceId`를 넣고, 수집기는 다른 장치 앞으로 온 명령을 실행하지도 응답하지도 않습니다. `deviceId`가 없는 명령은 받은 수집기가 모두 실행합니다. 장치별 토픽(`gmsl/<id>/cmd`)은 브로커 권한을 장치마다 나눌 때 쓸 수 있게 남겼습니다(`--mqtt-control-topic`).
- **REST API(사용자 → 서버)**: `GET /status`는 최신 상태를, `POST /control`은 명령을 받습니다. 서버는 명령을 MQTT로 장치에 전달하고 **장치의 응답(ack)을 기다렸다가** HTTP 응답으로 돌려줍니다. "보냈다"가 아니라 "장치가 실행했다/거부했다/응답이 없다"를 호출자가 바로 알 수 있도록 하기 위해서입니다(200 / 422 / 504).

```mermaid
sequenceDiagram
    participant U as 사용자
    participant SV as status-server
    participant B as Mosquitto
    participant C as collector

    U->>SV: POST /control {"command":"stop"}
    SV->>B: CONNECT, SUBSCRIBE video/control/ack
    SV->>B: PUBLISH video/control (QoS 1)<br/>{"id","command":"stop","deviceId"}
    B->>C: PUBLISH (QoS 1)
    C->>C: stopRecording()
    C->>B: PUBLISH video/control/ack<br/>{"id","ok":true}
    B->>SV: ack (id가 일치할 때까지<br/>대기, 최대 5초)
    SV->>B: DISCONNECT
    SV-->>U: 200 {"deviceId","command","ack"}
```

명령마다 연결을 새로 맺습니다. 서버가 MQTT 연결을 유지하지 않으므로 브로커가 재시작해도 복구할 세션이 없고, 제어 명령은 드물어 연결 비용은 문제가 되지 않습니다. 구독을 발행보다 먼저 해서 ack를 놓치지 않고, 다른 요청의 ack가 섞여 와도 요청 ID로 골라냅니다. 서버의 MQTT 코드(`server/mqtt_control.py`)도 상태 서버와 같은 이유로 표준 라이브러리만 씁니다.

### 9.2 OpenAPI: spec-first
`server/openapi.yaml`이 계약입니다. 이 하나의 명세로
- Python 서버(`status_server.py`)를 구현했고,
- Swagger UI로 문서와 시험 호출을 제공하며,
- Prism 목 서버(`docker compose --profile mock`)를 띄워 우리 서버 없이도 계약을 확인할 수 있고,
- C++ `StatusAggregator`가 이 스키마대로 문서를 만듭니다. C++ 통합 테스트와 Python 계약 테스트가 양쪽에서 필수 필드를 검사합니다.

서버는 표준 라이브러리만으로 작성했습니다. pip 설치가 없어 개발 PC, CI, `python:3.12-slim` 이미지에서 똑같이 동작합니다. 장치별 링 버퍼(최근 1000건) + JSONL 파일 기록. 다시 시작하면 최근 1시간 안에 보고한 장치를 파일 끝부분(최대 4 MB)에서 복원합니다. 오래된 장치까지 복원하면 장치를 지정하지 않은 요청이 모호해져서 제외했습니다. 요청 본문 크기 상한, 경로·본문 deviceId 일치 검사(409)를 넣었습니다. 연결 수와 시간, 장치 수, 파일 크기의 상한은 §15.5에 있습니다.

보고의 필수 항목은 과제 예시의 세 섹션(`channel_status`, `sync_status`, `sensor_status`)뿐이고, 나머지는 있으면 형식을 검사합니다. `deviceId`가 없는 보고는 `unnamed` 장치로 저장합니다. 이름을 밝힌 장치가 있으면 `GET /status`와 `POST /control`은 `unnamed`를 후보에서 뺍니다. 시험 삼아 보낸 보고 하나 때문에 실제 수집기의 조회와 제어가 "장치가 여러 대"라며 거절되지 않게 하려는 것입니다.

### 9.3 MQTT 클라이언트를 직접 구현한 이유
- 필요한 기능(CONNECT/Will, SUBSCRIBE, PUBLISH QoS 0/1, PUBACK, PING, 재접속)이 작고 명세가 명확합니다.
- 서드파티 의존(paho-mqtt-c/cpp)과 빌드 복잡도가 줄어듭니다.
- **코덱(순수 함수)과 전송(소켓 + 스레드)을 분리**해서 코덱은 명세 표의 바이트와 1:1로 대조하는 단위 테스트로, 전송은 실제 TCP를 쓰는 가짜 브로커로 테스트합니다.
- 트레이드오프: QoS 2, 세션 지속, 오프라인 큐는 구현하지 않았습니다. 이런 기능이 필요해지면 `mqtt::Client`를 paho로 바꾸는 게 맞고, 이 교체는 `MqttControlChannel`과 `Application` 두 곳에만 영향이 갑니다. TLS는 `IByteStream` 뒤에 추가했습니다(§15.5).
- 실제 Mosquitto와의 상호 운용은 `scripts/test_real_broker.sh`로 확인합니다.
- 송신이 QoS 0인 이유: ack와 online은 요청 ID로 짝을 맞추거나 retained로 최신 상태만 의미가 있는 메시지라, 재전송 관리(QoS 1 송신 큐)의 복잡도를 감수할 이득이 작습니다. 수신 명령은 QoS 1로 구독해 브로커에서 장치까지의 전달을 보장합니다.

## 10. SOLID 적용

| 원칙 | 적용 사례 |
|---|---|
| **S** 단일 책임 | `FrameSynchronizer`(그룹핑 규칙) / `SyncStage`(스레드·큐) / `SyncMonitor`(통계) / `SyncCsvLogger`(기록)을 분리. `MqttCodec`(바이트) / `mqtt::Client`(연결 수명) / `MqttControlChannel`(토픽↔명령). `ChannelRecorder`(순서·수명) / `IVideoEncoder`(압축) / `ISegmentWriter`(영속화). |
| **O** 개방-폐쇄 | 새 명령 = `ICommandHandler` 하나를 등록하면 끝(switch 수정 없음). 새 동기화 소비자 = `ISyncedSetListener` 구현 후 `addListener`. 새 센서 = `ISensorSource` 구현 후 `addSensor`. |
| **L** 리스코프 치환 | 테스트에서 `FakeEncoder`, `FakeWriter`, `FakeHttp`, `ManualClock`을 실제 구현 자리에 그대로 넣습니다. 인터페이스 계약(예: `flush()` 후 `isOpen() == false`)을 실제 구현 테스트로 함께 확인합니다. |
| **I** 인터페이스 분리 | 명령 핸들러는 `Application` 전체가 아니라 `IRecordingControl`(녹화 제어 8개 메서드)에만 의존합니다. `IStatusProvider`는 메서드 하나. `IFrameSink`는 `onFrame` 하나. |
| **D** 의존성 역전 | 상위 정책(동기화·녹화·보고)이 `IClock`, `IVideoEncoder`, `ISegmentWriter`, `IHttpClient` 같은 추상에 의존합니다. 구현체를 고르는 곳은 조립 루트(`Application::build`)입니다. 실제 V4L2 카메라나 하드웨어 인코더(NVENC)로 바꿀 때 기존 코드에서 고칠 곳은 이 함수뿐입니다. |

SOLID를 목표로 삼지는 않았습니다. 인터페이스는 **테스트 대역이 필요하거나 실제 하드웨어와 교체될 지점에만** 두었습니다. 예를 들어 `SegmentScheduler`, `FrameSynchronizer`, `Histogram`은 대체 구현이 필요 없는 값 객체·알고리즘이라 인터페이스 없이 구체 클래스로 둡니다.

## 11. 오류 처리와 장애 격리

| 상황 | 동작 |
|---|---|
| 설정 값 오류 | 시작 전에 `AppConfig::validate()`가 정확한 메시지로 거부합니다(예: matchWindow ≥ 주기/2, 지연 ≥ 주기, 잘못된 deviceId, 음수·범위 밖 값, 오타 난 키). 종료 코드 2. |
| 잘못된 인코더 설정 | 시작할 때 인코더를 시험으로 한 번 열어 바로 실패합니다. 종료 코드 1. |
| 원격 명령 값 오류 | `RecordingController`가 범위를 검사해 상태를 바꾸지 않고 사유를 반환하고, 오류 ack를 보냅니다. 파싱할 수 없는 페이로드(잘못된 UTF-8, `1e400`)에도 ack를 보냅니다. 64 KB를 넘거나 32단계보다 깊게 중첩된 명령은 파싱 전에 거부합니다(값 복사가 중첩마다 재귀하므로 스택 보호). 핸들러 예외는 `CommandDispatcher`가 실패 결과로 바꿉니다. |
| 카메라 링크 끊김 | `ChannelSupervisor`가 감지해 백오프로 재연결합니다. 그동안 나머지 채널은 부분 세트로 계속 기록합니다(§15.1). |
| 잘못된 MQTT 바이트 | `ProtocolError` → 세션을 끊고 백오프 후 재접속. |
| 브로커 / 상태 서버 다운 | 재접속·백오프. 캡처 파이프라인에는 영향 없음(통합 테스트로 확인). |
| 브로커가 응답 없이 사라짐 (전원 차단, NAT 만료) | 보내기는 10초 시간 제한(`SO_SNDTIMEO`, TLS도 같은 10초)으로 끝나고 재접속합니다. 발행을 계속하는 중에도 받은 것이 keep-alive/2 동안 없으면 PINGREQ를 보내고, 응답이 없으면 keep-alive 뒤 재접속합니다. 발행만으로는 브로커가 살아 있는지 알 수 없기 때문입니다. |
| 링크 손실 / 늦은 프레임 | 부분 세트, `missingFramesPerChannel`, `lateFrames`로 집계. 나머지 채널은 계속 기록합니다. |
| 인코딩 / 디스크 오류 | 해당 채널만 오류 카운트 + 로그(빈도 제한). 다음 프레임은 새 파일(`_r1`)에 기록합니다. 다른 채널은 영향 없음. 종료 코드 3으로 알립니다. 인코딩 오류면 그 전까지 저장한 세그먼트를 정상으로 닫습니다. **쓰기 오류**면 그 세그먼트는 완성본이 아니므로 이름을 바꾸지도 `segments.csv`에 올리지도 않습니다. 프레임이 없으면 지우고, 있으면 `.part`로 남깁니다. `segments.csv` 쓰기가 실패한 행은 보관했다가 다음 행과 함께 씁니다. |
| 파이프라인 스레드의 예외 | `StageThread`가 future로 전달합니다. `Application`이 나머지를 정상 순서로 멈춰 녹화한 부분을 저장하고, 종료 코드 4로 끝납니다(§16.2). |
| SIGINT / SIGTERM | 시그널 핸들러는 atomic 플래그만 설정(async-signal-safe). 정상 종료 경로로 drain합니다. |
| SIGPIPE | 무시합니다. 원격 쪽이 연결을 끊어도 쓰기 오류로 처리될 뿐 녹화가 죽지 않습니다(DEVLOG §10.3). |

## 12. 테스트 전략

| 층 | 무엇을 | 어떻게 |
|---|---|---|
| 순수 로직 | 동기화 알고리즘, 세그먼트 결정, MQTT 코덱, 명령 파싱, 히스토그램 | 스레드·시계 없이 결정적으로 테스트. 경계값(명세 표), 속성 테스트(도착 순서 무관성) |
| 동시성 구성 요소 | BoundedQueue(MPSC 무손실, 블록·close 의미), 버퍼 풀, 샘플러, 리포터 | 실제 스레드. 타이밍 의존 단언은 넉넉한 범위로 |
| 어댑터 | x264(SPS/PPS/IDR, keyint, 강제 IDR), 파일 라이터(.part rename), HTTP 클라이언트 | 실제 라이브러리 사용 |
| 통합 | 전체 파이프라인, FSYNC/free-run, HTTP, MQTT(재접속 포함), 실행 중 원격 제어 | 실제 스레드·TCP. 브로커와 서버는 테스트 안에서 띄우므로 `ctest`만으로 실행. 파일·네트워크 입력 테스트는 ffmpeg를 자식 프로세스로 실행(없으면 건너뜀) |
| 시스템 | 2MP×4×30fps 30초 | `run_demo.sh` + `verify_sync.py` + `inspect_h264.py` |
| 스모크 | 수집기·서버를 실제 프로세스로 띄워 44개 항목 검사 | `scripts/smoke_test.py` |
| 실제 상대방 | Mosquitto(평문·TLS), HTTPS 서버, ffmpeg 디코딩 | `scripts/test_real_broker.sh`, CI |
| 커버리지 | `src/`의 줄 91.0 % (gcov) | `scripts/coverage.py`. CI에서 85 % 아래면 실패 |
| 메모리·동시성 결함 | 전체 스위트 | ASan+UBSan, TSan 빌드 (`run_tests.sh --sanitize`) |

## 13. 실제 하드웨어로 옮길 때

| 시뮬레이션 | 실제 구현 | 영향 범위 |
|---|---|---|
| `SimulatedGmslCamera` | `DeviceCamera` + `V4l2Device` (구현됨, `video.backend: v4l2`. USB 웹캠으로 시험, GMSL 카메라는 미검증, §15.6) | 설정만 변경 |
| `FsyncTriggerGenerator` | deserializer FSYNC 레지스터 설정(I2C). 펄스는 하드웨어가 생성하므로 V4L2 경로는 트리거를 쓰지 않습니다. 레지스터 설정 자체는 미구현 | deserializer 드라이버 |
| 트리거 history 8 | V4L2 버퍼 큐 깊이(`VIDIOC_REQBUFS`) | — |
| `SteadyClock` | 그대로 (V4L2와 같은 CLOCK_MONOTONIC). 다른 시계를 쓰는 드라이버는 `DeviceCamera`가 도착 시각으로 대신함(DEVLOG §15.3) | 없음 |
| `X264Encoder` | Jetson이면 NVENC (`IVideoEncoder` 구현) | 새 클래스 |
| `SimulatedSensorSource` | I2C/SPI 드라이버 (`ISensorSource` 구현) | 새 클래스 |

실제 하드웨어에서 skew를 키우는 요인과 확인할 점:
- 롤링 셔터 센서는 행마다 노출 시각이 다르므로 "노출 시작"의 정의를 센서·드라이버와 맞춰야 합니다.
- 드라이버가 타임스탬프를 SOF가 아니라 EOF 인터럽트에서 찍으면, 링크·CSI 지연의 채널 간 차이가 그대로 skew에 들어갑니다.
- 센서 노출 시간(AE)이 채널마다 다르면 노출 중앙 시각이 어긋납니다. 노출 중앙으로 보정할지 결정해야 합니다.
- 소프트웨어 측(그룹핑·측정·검증)은 그대로 재사용됩니다. 시뮬레이션은 **이 소프트웨어가 옳다는 것**을 증명하고, 실제 skew 값은 하드웨어 측정으로 다시 확인해야 합니다.

## 14. 한계와 개선 방향

- **GMSL 하드웨어 미검증**: V4L2 경로는 USB 웹캠 한 대(C920, YUYV)로만 시험했습니다. 열기, 녹화, 분리 뒤 재연결은 실제 드라이버에서 확인했지만 GMSL 드라이버, `uyvy`·`nv12` 형식, 여러 장치의 동기화는 확인하지 못했습니다(DEVLOG §25).
- **비정상 종료 때 마지막 약 1초 손실**: 1초마다 운영체제에 넘기므로 프로세스가 죽는 경우에는 그 앞까지 남습니다. `fsync`는 하지 않아 정전 때는 더 잃을 수 있고, 시험하지 않았습니다.
- **설정 가능하지만 재시작이 필요한 값**: 브로커 주소, 해상도 등은 실행 중에 바꿀 수 없습니다.
- **스레드 우선순위**: 실제 장치에서는 캡처·동기화 스레드에 `SCHED_FIFO`와 CPU 고정이 필요할 수 있습니다(권한 필요). 시뮬레이션에서는 트리거 history로 스케줄링 지연을 흡수합니다(DEVLOG §2).
- **시계 동기화**: 여러 장치에 걸친 동기화(PTP/gPTP)는 범위 밖입니다. 단일 장치 안에서 채널 간 동기만 다룹니다.

## 15. 과제 범위를 넘어 추가한 기능

모두 기존 인터페이스 뒤에 구현체를 더하는 방식으로 넣었습니다. 기존 코드에서 바뀐 부분은 아래 표와 같습니다.

| 기능 | 추가한 지점 | 바뀐 기존 코드 |
|---|---|---|
| 카메라 재연결 | `IVideoSource::reconnect()`, `ChannelSupervisor` | 조립 루트, 상태 보고 |
| MP4 | `ISegmentWriter` 구현 추가 | 공통부를 `SegmentFileWriter`로 추출 |
| 디스크 관리 | `SegmentManifest` 이벤트 구독, `PeriodicTask`로 1초마다 확인 | 조립 루트, `SegmentFileWriter`(실패한 세그먼트를 알림) |
| TLS | `IByteStream` 구현 추가 | `mqtt::Client`가 소켓 대신 스트림 사용 |
| V4L2 | `IVideoSource` 구현 추가 | 조립 루트 |

### 15.1 카메라 재연결

MQTT와 HTTP에는 처음부터 재접속이 있었지만 카메라에는 없었습니다. 링크가 끊긴 채널은 복구되지 않은 채 조용히 부분 세트만 만들었습니다.

```mermaid
stateDiagram-v2
    [*] --> Starting
    Starting --> Healthy: 첫 프레임
    Starting --> Down: stallTimeout 동안 프레임 없음
    Healthy --> Down: stallTimeout 동안 프레임 없음
    Down --> Down: reconnect() 재시도 (200 ms → 최대 1 s)
    Down --> Healthy: 프레임 재개
    Healthy --> Finished: 입력이 의도대로 끝남 (loop 없는 파일)
    Finished --> [*]
```

- **복구의 기준은 실제 프레임**입니다. `reconnect()`가 true를 돌려줘도 프레임이 오기 전에는 Down입니다.
- **끝난 입력은 장애가 아닙니다**: `loop: false`인 파일이 끝나면 `IVideoSource::finished()`가 true가 되고 채널은 `finished`가 됩니다. 처음에는 이 구분이 없어서, 파일이 끝난 뒤의 정적을 장애로 보고 재연결했고, 재연결은 파일을 처음부터 다시 재생했습니다(DEVLOG §14.3).
- **`reconnect()`는 잠금 밖에서** 부릅니다. 파일 입력의 재연결은 첫 프레임 디코딩까지 최대 5초가 걸리는데, 잠금을 쥐고 기다리면 `snapshot()`을 부르는 상태 보고·지표·MQTT가 모두 함께 멈춥니다. 재연결할 채널은 잠금 안에서 고르고, 결과는 다시 잠금을 잡고 반영합니다. 채널 목록은 감시 스레드만 바꾸므로 그 사이 인덱스가 바뀌지 않습니다. 종료할 때는 `cancelReconnect()`로 이 기다림을 끊습니다. 그러지 않으면 멈춘 파일 입력마다 최대 5초가 걸려 Docker의 종료 시간(15초)을 넘길 수 있습니다.
- 상태 기계 전체가 `tick()` 하나에 있고 시간은 `IClock`에서 받으므로, 스레드 없이 `ManualClock`으로 백오프 간격까지 정확히 시험합니다.
- `gmsl/<id>/event`로 상태 변화를 알리고, 상태 보고와 지표에 채널별 상태·재시도·중단 시간이 들어갑니다.
- 장애 주입: `inject_link_failure{channel, seconds}` 명령(시뮬레이션 전용. V4L2 경로에는 등록되지 않습니다).

실측(1080p×4, ch1에 2초 장애, 실제 브로커. `samples/recovery_run/`): 감지 0.52초, 복구까지 2.97초, 나머지 채널의 추가 손실 0, 기준 초과 세트 0, 최대 skew 729 µs. 처음에는 백오프 상한이 5초라 복구에 3.56초가 걸려 상한을 1초로 낮췄습니다.

### 15.2 MP4

외부 라이브러리 없이 ISO BMFF를 직접 씁니다(`Mp4SegmentFileWriter`). 캡처 시각이 트랙 타이밍이 되므로 파일 자체에 실제 프레임 시각이 남습니다.

| | raw `.h264` | `.mp4` |
|---|---|---|
| 재생 | ffmpeg·VLC 등 일부 | 대부분의 플레이어 |
| 파일에 타이밍 | 없음 (`.frames.csv`) | 있음 |
| 비정상 종료 | 끊긴 지점까지 디코딩 가능 | 마지막 조각(약 1초)을 뺀 나머지 재생 가능 |

녹화 중과 완성 후의 구조가 다릅니다.

```text
녹화 중   ftyp  free  moov  moof mdat  moof mdat  ...      (fragmented MP4)
완성 후   ftyp  mdat[ ............................ ]  moov  (일반 MP4)
```

- **녹화 중**: 약 1초마다 그 구간의 인덱스(`moof`)와 데이터를 함께 쓰고 flush합니다. 프로세스가 죽어도 마지막으로 완성된 조각까지 재생됩니다.
- **닫을 때**: 전체 인덱스를 끝에 쓴 다음, 맨 앞에 비워 둔 16바이트를 큰 `mdat` 헤더로 덮어써 그 사이를 모두 데이터로 만듭니다. 헤더를 마지막에 바꾸므로 닫는 도중에 죽어도 조각 형태로 재생됩니다.
- **이렇게 한 이유**: fragmented MP4로 끝내면 더 간단하지만, 일부 플레이어와 편집기가 잘 다루지 못합니다. 완성된 파일은 전과 같은 일반 MP4로 두었습니다. 대가는 채널당 최대 1초의 데이터를 메모리에 두는 것과 조각마다 약 0.6 KB입니다.

B-프레임이 있는 설정을 위해 디코드 순서와 표시 순서가 다르면 `ctts`를 씁니다. ffmpeg로 B-프레임 유무 모두 디코딩을 확인했습니다.

### 15.3 디스크 관리

`storage.maxTotalMB`/`minFreeMB`를 넘으면 가장 오래된 세그먼트를 **모든 채널에서 함께** 지웁니다. 일부 채널만 지우면 남은 기록이 동기 세트가 아니게 되기 때문입니다. 가장 최신 세그먼트는 지우지 않습니다. 이전 실행이 비정상 종료하며 남긴 `.part`는 재생할 수 있으므로 지우지 않고 용량에 포함합니다. 영상이 없는 것만 시작할 때 지웁니다. 이전 실행의 기록도 용량에 포함하고 먼저 지우며, 영상이 모두 지워진 실행 폴더는 통째로 지웁니다. 삭제 내역은 `deleted_segments.csv`에 남아, 검증 스크립트가 "의도적 삭제"와 "사라진 파일"을 구분합니다.

상한은 시작할 때, 1초마다, 세그먼트를 닫을 때 확인합니다. 닫을 때만 확인하면 디스크가 꽉 찼을 때 멈춥니다. 저장에 실패한 세그먼트는 닫히지 않으므로 삭제도 일어나지 않고, 지울 영상이 있어도 계속 실패하기 때문입니다. 이번 실행에서 실패해 `.part`로 남은 파일도 용량에 넣어 차례가 되면 지웁니다. 삭제 기록은 파일을 지운 다음에 씁니다. 꽉 찬 디스크에는 그 전에 쓸 자리가 없습니다.

지우거나 세는 대상은 `run_*/ch<N>/ch<N>_seg*`뿐입니다. 출력 폴더에 있는 다른 프로그램의 파일은 건드리지 않고, 읽을 수 없는 폴더(별도 디스크의 `lost+found`)는 건너뜁니다.

### 15.4 Prometheus / Grafana

`GET /metrics`는 상태 문서(`DeviceStatus`)를 변환한 결과입니다(`renderPrometheus`, 순수 함수). 원본이 하나이므로 HTTP 보고와 지표가 어긋날 수 없습니다. skew는 히스토그램으로 내보내 시간대별 p99를 볼 수 있습니다. `docker compose --profile monitoring`으로 Prometheus와 대시보드를 함께 띄웁니다. 대시보드는 브라우저로 열어 그래프 6개와 링크 장애 표시를 확인했습니다(DEVLOG §25).

### 15.5 보안

| 경로 | 방식 |
|---|---|
| MQTT | TLS 1.2+ (`IByteStream` 뒤의 `TlsStream`), 서버 인증서·호스트 이름 검증, 선택적 클라이언트 인증서, 사용자명/비밀번호 |
| HTTP 보고 | HTTPS, Bearer 토큰(서버는 상수 시간 비교) |
| 제어 전달(서버 → 브로커) | `--mqtt-tls-ca`로 TLS |
| 비밀값 | 토큰, 비밀번호, 카메라 주소에 든 비밀번호를 `config_used.json`, 요약 파일, 로그에 `***`로 기록. ffmpeg의 오류 메시지도 주소를 그대로 출력하므로 파이프로 받아 가린 뒤 기록 |

암호화와 인증은 선택이고 기본은 꺼져 있습니다. 그래서 Compose의 포트와 상태 서버는 기본으로 이 PC에서만 접속할 수 있습니다(`BIND_ADDRESS`, `--host`로 변경). 접속할 수 있는 상대가 자원을 끝없이 쓰지 못하게 상한도 두었습니다.

| 상한 | 값 | 없으면 |
|---|---|---|
| 수신 MQTT 메시지(수집기, 서버) | 256 KB까지만 보관, 나머지는 받는 대로 버림 | 명령 크기 검사(64 KB) 전에 최대 256 MB가 메모리에 쌓임 |
| HTTP 요청 본문 | 256 KB | 요청 하나로 메모리를 채움 |
| 상태 기록 메모리 | 전체 64 MB, 많이 쓰는 장치의 오래된 보고부터 버림. JSON 텍스트로 보관 | 큰 보고를 반복해 메모리를 채움(파싱한 객체는 텍스트의 10배까지 커짐) |
| HTTP 연결 | 동시 100개, 요청 하나를 60초 안에 다 보내야 함. 꽉 차면 가장 오래 기다린 연결을, 없으면 응답을 1초 넘게 읽지 않은 연결을 끊고 새 연결을 받음 | 말 없는 연결이 스레드를 계속 차지함 |
| ack를 기다리는 `/control` | 동시 20개, 넘으면 503 | 응답 없는 장치로 보낸 명령이 연결을 모두 차지함 |
| 지표 서버 연결 | 처리 4개, 대기 16개, 연결마다 요청 하나 | 파일 디스크립터가 바닥나 다음 세그먼트를 열지 못함 |
| 상태 서버의 응답(수집기 쪽) | 1 MB | 끝없는 응답이 수집기 메모리를 채움 |
| 컨테이너 로그 | 서비스마다 30 MB | Docker 기본값은 무제한 |
| TLS 핸드셰이크 | 연결마다의 스레드에서 처리 | 핸드셰이크를 멈춘 클라이언트 하나가 다른 접속을 모두 막음 |
| 장치별 기록 파일 | 16 MB마다 교체, 이전 파일은 하나만 보관(장치당 최대 약 32 MB) | 디스크가 찰 때까지 커짐 |
| 장치 수 | 100대, 넘으면 1시간 넘게 조용한 장치를 파일과 함께 지우고, 없으면 새 장치만 503 | 이름을 바꿔 가며 파일을 끝없이 만들 수 있음 |

너무 큰 MQTT 메시지에 연결을 끊지 않는 이유는 retained 메시지 때문입니다. 끊으면 재접속할 때마다 같은 메시지를 다시 받아 끊기기를 반복합니다. 앞부분만 남긴 메시지는 여전히 64 KB를 넘으므로 "너무 크다"는 ack로 거절됩니다.

이 PC에서만 접속할 수 있어도 브라우저는 이 PC에서 돕니다. 그래서 아무 웹페이지나 `POST http://localhost:8080/control`을 보내 녹화를 멈출 수 있었습니다. 브라우저는 다른 출처로 보내는 POST에 항상 `Origin`을 붙이므로, 허용하지 않은 `Origin`이 있으면 403으로 거절합니다. 수집기와 curl은 이 헤더를 보내지 않아 영향이 없습니다. Swagger UI만 Compose에서 허용합니다(`--allow-origin`).

retained로 저장된 명령은 실행하지 않습니다. 브로커가 접속할 때마다 다시 주기 때문에, 예전 `stop` 하나가 이후의 모든 녹화를 시작하자마자 끝내게 됩니다. 로그는 메시지 하나를 한 줄로 쓰고 제어 문자는 이스케이프합니다. 명령 이름에 줄바꿈을 넣어 가짜 로그를 만들 수 없게 하려는 것입니다.

막지 못하는 것도 있습니다. 인증 없이 열어 두면 100개의 이름으로 계속 보고하는 상대가 새 장치의 등록을 막을 수 있고, 조회는 토큰을 켜도 열려 있습니다. ffmpeg에 넘기는 카메라 주소는 같은 PC의 `ps`에 보입니다.

OpenSSL은 선택 의존입니다(`-DGMSL_ENABLE_TLS=ON`). 없이 빌드한 바이너리에 TLS 설정을 주면 시작할 때 거부합니다. `SSL` 객체는 스레드 안전하지 않은데 MQTT는 읽기와 쓰기가 서로 다른 스레드이므로, 소켓을 논블로킹으로 두고 SSL 호출만 잠근 뒤 대기(`poll`)는 잠금 밖에서 합니다.

### 15.6 V4L2 백엔드

```mermaid
flowchart LR
    S[ChannelSupervisor] -->|reconnect| C[DeviceCamera<br/>스레드·복구·변환]
    C --> D{{IVideoDevice}}
    D --> V[V4l2Device<br/>ioctl]
    D --> F[FakeDevice<br/>단위 테스트]
```

`DeviceCamera`가 스레드와 복구를, `V4l2Device`가 시스템 콜만 맡습니다. 그래서 하드웨어 없이도 시퀀스 공백 집계, 짧은 버퍼 처리, 장치 오류 후 재연결을 시험할 수 있습니다. 장치를 소유한 스레드는 하나뿐이고, `reconnect()`는 그 스레드에 재개방을 요청하므로 대기 중인 장치가 닫히는 일이 없습니다. 장치가 없어도 수집기는 시작하며, 꽂히면 복구합니다.

실제 드라이버로는 USB 웹캠(C920, `uvcvideo`)을 WSL 2에 붙여 시험했습니다. ioctl 순서가 그대로 동작했고, 녹화 중 카메라를 떼었다 다시 붙이면 스스로 복구했습니다. 이 시험에서 첫 프레임이 기본 `stallTimeoutMs`(500)보다 늦게 와 재연결만 반복하는 문제를 찾아, 실제 입력(`v4l2`, `webcam`, `network`)은 모두 3000/10000을 기본값으로 씁니다. GMSL 카메라에서는 드라이버별 조정이 필요할 수 있습니다(DEVLOG §25).

### 15.7 분석 도구

- `scripts/preview_mosaic.py`: 한 세그먼트의 전 채널을 격자 영상으로 합칩니다. 테스트 패턴의 흰 상자가 프레임 번호에 따라 움직이므로 동기화를 눈으로 확인할 수 있습니다(`samples/mosaic_frame.png`).
- `scripts/align_sensors.py`: 세트마다 가장 가까운 센서 샘플을 붙입니다. 영상과 센서가 같은 시계를 쓰므로 오프셋 추정이 필요 없습니다.

## 16. 입력 소스, 저장 스레드, libcurl

과제가 요구한 입력 방식, 스레드 간 결과 전달, 저장 전용 스레드, libcurl의 자세한 설계입니다. 입력, 저장, HTTP는 기존 인터페이스(`IVideoSource`, `IVideoDevice`, `ISensorSource`, `ISegmentWriter`, `IHttpClient`)의 구현으로 넣어 그것을 쓰는 코드가 바뀌지 않습니다. 동기화와 인코딩 스레드는 예외를 전달하도록 `StageThread`로 바꿨습니다(§16.2).

### 16.1 파일·웹캠·네트워크 영상 (`video.backend`)

```mermaid
flowchart LR
    T[FSYNC 트리거] --> FS[FileVideoSource]
    FS --> FD{{IVideoDevice}}
    W[WebcamVideoSource] --> DC[DeviceCamera]
    N[NetworkStreamVideoSource] --> DC
    DC --> FD
    FD --> CV[OpenCvVideoDevice<br/>cv::VideoCapture, 웹캠]
    FD --> FF[FfmpegVideoDevice<br/>ffmpeg 자식 프로세스]
    FD --> FK[FakeVideoDevice<br/>단위 테스트]
```

- **디코딩은 ffmpeg 프로세스로**: `FfmpegVideoDevice`가 ffmpeg를 `posix_spawnp`로 띄우고, 지정 해상도의 NV12 raw 프레임을 파이프로 읽습니다. libav*를 링크하지 않으므로 빌드 의존성이 늘지 않고, 디코더가 죽어도 수집기는 장치 오류로 보고 재연결합니다. 파이프가 차면 ffmpeg가 기다리므로 디코딩 속도가 자연히 소비 속도에 맞춰집니다.
- **웹캠은 OpenCV `VideoCapture`로**: 명세가 지정한 방식입니다. 처음에는 ffmpeg로 읽었지만 명세에 맞춰 바꿨습니다(DEVLOG §20). `OpenCvVideoDevice`가 `IVideoDevice`를 구현하므로 스레드, 재연결, 동기화 코드는 그대로입니다. `VideoCapture::read()`는 카메라가 멈추면 최대 10초를 기다려 종료와 재연결을 막으므로, `waitAny()`로 100 ms씩 기다립니다. OpenCV가 주는 BGR을 설정 크기로 바꾸고 I420으로 변환합니다. OpenCV 없이 빌드하면 웹캠을 ffmpeg로 읽습니다(libcurl과 같은 방식).
- **자식 프로세스에 넘기는 것은 stdin/stdout/stderr뿐**: 수집기가 연 세그먼트 파일(`ofstream`은 close-on-exec로 열 수 없음)이 ffmpeg에 상속되면, 보관 정리가 지운 파일의 공간이 ffmpeg가 끝날 때까지 반환되지 않습니다. 생성할 때 3번 이상의 핸들을 모두 닫습니다. ffmpeg는 자기 프로세스 그룹에서 돌아서, 터미널의 Ctrl+C는 수집기만 받고 ffmpeg는 수집기가 정리하면서 끝냅니다.
- **`loop: false`**: 파일이 끝나면 채널은 `finished` 상태가 되고 다시 열지 않습니다(§15.1).
- **파일은 FSYNC로 맞춤**: `FileVideoSource`는 펄스마다 다음 프레임을 하나 꺼내고 캡처 시각을 펄스 시각으로 찍습니다. 같은 트리거를 쓰는 채널은 같은 시각을 받으므로, 파일 입력도 `verify_sync.py`를 그대로 통과합니다. 파일의 원래 fps와 관계없이 설정한 fps로 재생되고, 트리거가 없으면 스스로 fps에 맞춰 돕니다.
- **시작할 때 첫 프레임까지 디코딩**: ffmpeg 시작(파일 탐색, 디코더 열기)에는 수십~수백 ms가 걸립니다. 처음에는 입력 스레드에서 장치를 열었기 때문에 빨리 준비된 채널만 첫 펄스를 받아 처음 몇 세트가 불완전했습니다. 지금은 `start()`에서 장치를 열고 첫 프레임까지 받아 둡니다. `Application`은 모든 카메라의 `start()`가 끝난 뒤 트리거를 시작하므로 첫 펄스부터 모든 채널이 준비되어 있습니다(12초 녹화 기준 불완전 세트 3 → 0). 디코딩할 수 없는 파일도 여기서 바로 실패하므로 `reconnect()`가 정확히 false를 돌려줍니다.
- **웹캠·네트워크는 자기 시계로 동작**: 트리거로 맞출 수 없으므로 `DeviceCamera`를 그대로 쓰고(스레드, 변환, 재연결), 네트워크는 프레임이 도착한 시각을, 웹캠은 드라이버가 찍은 시각을 캡처 시각으로 씁니다(드라이버 시각이 이 PC의 시계와 1초 넘게 다르면 도착 시각). 여러 실시간 입력은 소프트웨어 그룹핑만 되며 2 ms 보장 대상이 아닙니다. RTSP는 패킷 손실을 피하려고 TCP로 받습니다.
- **HLS는 영상 속도로 읽음**: HLS는 몇 초짜리 조각이 한꺼번에 도착합니다. 도착 시각을 그대로 쓰면 프레임이 약 1 ms 간격으로 찍히고, 동기화가 매칭 윈도(10 ms)마다 채널당 한 장만 남겨 나머지를 버립니다. 그래서 `.m3u8` 입력에는 ffmpeg의 `-re`를 붙여 영상의 원래 속도로 읽습니다. ffmpeg는 최신 조각보다 몇 조각 앞에서 시작하므로 그만큼이 버퍼가 되고, 지연도 그만큼 생깁니다(DEVLOG §18).
- **웹캠에는 모드를 요청**: 형식(`video.webcamFormat`), 크기, fps를 `VideoCapture::set()`으로 요청합니다. 요청일 뿐이라 카메라에 없는 값이면 가장 가까운 모드로 열리고, 거절된 항목은 로그에 남깁니다. 실제 속도도 카메라가 정합니다. 기본값은 `mjpeg`입니다. 처음에는 "없는 모드를 요청하면 열기에 실패한다"는 이유로 아무것도 넘기지 않았습니다. 그런데 실제 C920은 기본값이 raw YUYV 1920×1080이었고, USB/IP로는 1.5초에 1장꼴로만 들어와 채널이 한 번도 살아나지 못했습니다(DEVLOG §17).
- **다시 연 뒤 기다리는 시간은 늘어남**: `reconnect()`가 성공했다고 복구된 것은 아닙니다. 첫 프레임이 `stallTimeout`보다 늦게 오는 입력(USB/IP 웹캠의 여는 시간 약 0.9초, RTSP의 키프레임 대기)을 매번 `stallTimeout` 뒤에 다시 열면 영원히 재시작합니다. 그래서 성공한 재연결 뒤에도 `max(stallTimeout, backoff)`만큼 기다리고 backoff를 두 배로 늘립니다. 프레임이 오면 backoff가 초기화됩니다. 상한이 여는 시간보다 짧으면 이것만으로는 부족하므로, V4L2·웹캠·네트워크 입력은 기본값도 다릅니다(`stallTimeoutMs` 3000, `reconnectMaxMs` 10000).
- **시험**: 파일은 `samples/input/`의 샘플로, 네트워크 입력은 테스트가 띄운 로컬 ffmpeg UDP 송신, HTTP로 내주는 HLS 조각, 테스트용 RTSP 서버(`FakeRtspServer`)로 시험합니다. RTSP 서버는 ffmpeg가 보낸 H.264 RTP를 RTSP 연결에 실어 보내고, 연결을 끊어 재연결도 확인합니다. 웹캠은 OpenCV로 디코딩한 영상의 색과 크기를 자동 테스트로 확인하고, 로지텍 C920을 WSL 2에 USB/IP로 붙여 실제로 녹화했습니다(DEVLOG §17, §20). 같은 카메라를 USB에 직접 연결한 시험은 Windows에서 읽어 네트워크 입력으로 넘겼습니다(DEVLOG §22).

### 16.2 `std::promise` / `std::future`

| 위치 | 용도 |
|---|---|
| `DeviceCamera::reconnect()`, `FileVideoSource::reconnect()` | 감시 스레드가 재연결을 요청하면 장치를 소유한 입력 스레드가 다음 루프에서 장치를 다시 열고 `promise<bool>`로 결과를 돌려줍니다. 동시에 들어온 요청은 `shared_future`로 같은 시도의 결과를 함께 받습니다. 스레드가 끝나면 남은 요청에 false를 돌려주므로 `stop()`과 경쟁해도 멈추지 않습니다. 예전의 플래그 + 조건 변수 두 개를 대신합니다. |
| `AsyncSegmentWriter::close()` | 저장 스레드가 세그먼트를 닫은 뒤 `promise<void>`를 채웁니다. 인코더 스레드는 그때까지 기다리므로, `close()`가 돌아오면 파일이 디스크에 있고 `segments.csv`에 올라 있습니다. 저장 중 오류가 났으면 완료를 알리기 전에 예외를 넘겨 두고, `close()`가 그것을 꺼내 던집니다. 예외를 읽고 해제하는 쪽은 부른 스레드 하나뿐입니다. |
| `StageThread` (`SyncStage`, `ChannelRecorder`) | 파이프라인 스레드의 결과를 `shared_future<void>`로 내놓습니다. 정상 종료면 값, 예외로 끝났으면 그 예외입니다. `Application::run()`이 0.1초마다 확인하고, 실패한 단계가 있으면 정상 종료와 같은 순서로 나머지를 멈춘 뒤 종료 코드 4를 돌려줍니다. |

그냥 `std::thread`에서 예외가 빠져나가면 `std::terminate`로 프로세스가 죽고, 쓰던 세그먼트는 `.part`로 남습니다. 동기화 스레드에 일부러 예외를 넣어 비교하면, 전에는 저장된 세그먼트가 0개였고 지금은 그때까지의 모든 채널 영상이 저장됩니다. 끝난 단계는 입력 큐를 닫아서, 앞 단계가 가득 찬 큐에서 영원히 기다리지 않게 합니다. 프레임 하나나 세그먼트 하나의 인코딩·저장 오류는 여기까지 오지 않습니다. 세고 나서 녹화를 계속합니다.

### 16.3 저장 전용 스레드 (`AsyncSegmentWriter`)

`ChannelRecorder`가 쓰는 `ISegmentWriter`를 감싸는 데코레이터입니다. 인코더 스레드는 패킷을 큐에 넣고 바로 돌아가고, 저장 스레드가 실제 파일 쓰기를 합니다. 그래서 fsync, 쓰기 캐시 포화, 네트워크 저장소 지연이 인코딩 타이밍을 흔들지 않습니다.

- 저장 중 오류는 저장 스레드가 첫 오류만 보관하고 그 세그먼트의 나머지 쓰기를 건너뜁니다. 다음 `write()`나 `close()`(future를 통해)가 인코더 스레드에서 그 예외를 다시 던지므로, `ChannelRecorder`의 기존 오류 처리(세그먼트를 닫고 새 파일 시작)가 그대로 동작합니다.
- 오류가 나도 세그먼트는 닫으므로 그 전까지 쓴 내용은 남습니다.
- 큐는 Block 정책입니다(§7).

### 16.4 libcurl HTTP 클라이언트

`CurlHttpClient`는 easy 핸들 하나를 재사용해서 보고 사이에 연결을 유지합니다. 멀티스레드 프로세스이므로 `CURLOPT_NOSIGNAL`을 켜고, 허용 프로토콜을 http/https로 제한합니다. HTTPS는 libcurl 자체 TLS를 쓰므로 `-DGMSL_ENABLE_TLS` 없이도 동작합니다. CMake가 libcurl을 찾으면 `GMSL_HAS_CURL`로 빌드되어 상태 보고에 쓰이고, 없으면 기존 cpp-httplib 클라이언트를 씁니다. CI의 TLS 작업은 libcurl 없이 빌드해 cpp-httplib의 HTTPS 경로도 계속 시험합니다.

### 16.5 CSV 센서 (`sensors.source: "csv"`)

`CsvSensorSource`는 `time_s,value` 또는 `time_s,x,y,z` 형식의 파일을 녹화된 속도대로 재생합니다. 첫 `read()`를 첫 행에 맞추고, 이후에는 시각이 지난 마지막 행을 돌려주므로 폴링 주기와 관계없이 원래 속도로 재생됩니다. 반복 재생 시 주기는 마지막 행 + 행 간격의 중앙값입니다. 파일 전체를 생성자에서 검사하므로 잘못된 파일은 녹화 도중이 아니라 시작할 때 파일 이름과 줄 번호와 함께 실패합니다.
