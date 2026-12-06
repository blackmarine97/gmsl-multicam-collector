# 이어서 할 일 (작업 인수인계)

다른 PC에서 작업을 이어 가기 위한 메모입니다. 제출 전에 지우거나 정리합니다.

- 제출 기한: **2026-12-31** (연장됨)
- 마지막 상태: 명세 12개 항목 모두 구현, 로컬 테스트(Release·ASan·TSan·스모크·Python·실제 브로커) 전부 통과

## 1. 과제 명세 대조 결과

과제 PDF(StradVision 시스템 개발자 역량 평가)를 항목별로 코드와 대조해 12개의 차이를 찾았습니다.

### 완료 (12개 모두)

| # | 명세 | 구현 위치 |
|---|---|---|
| 1 | 서버 `POST /control` → MQTT로 장치에 전달 | `server/status_server.py`, `server/mqtt_control.py` |
| 2 | 서버 `GET /status` (저장 파일 목록 포함) | `server/status_server.py`, `src/storage/RecentSegments.*` |
| 3 | 상태 POST 간격 20~30초 | `src/app/AppConfig.*` (`status.allowShortInterval`은 테스트 전용) |
| 4 | MQTT `video/status` 발행, `video/control` 구독 | `src/net/MqttControlChannel.*`, `src/core/PeriodicTask.*` |
| 5 | 상태 JSON `channel_status`, `sync_status{max_offset_ms, locked}`, `sensor_status` | `src/app/StatusAggregator.cpp`, `src/sync/SyncMonitor.*` |
| 6 | 인터페이스 이름 `IVideoSource`, `ISensorSource` | `src/capture/IVideoSource.hpp`, `src/sensor/ISensorSource.hpp` |
| 7 | `FileVideoSource`, `WebcamVideoSource`, `NetworkStreamVideoSource` | `src/capture/FileVideoSource.*`, `LiveVideoSources.*`, `FfmpegVideoDevice.*` (ffmpeg 자식 프로세스) |
| 8 | `CsvSensorSource` | `src/sensor/CsvSensorSource.*` |
| 9 | `std::future` / `std::promise` | 재연결 요청(`DeviceCamera`, `FileVideoSource`), 세그먼트 닫기 대기(`AsyncSegmentWriter`) |
| 10 | 저장 전용 스레드 | `src/storage/AsyncSegmentWriter.*` (채널마다 인코더 스레드와 저장 스레드 분리) |
| 11 | libcurl HTTP 클라이언트 | `src/net/CurlHttpClient.*` (libcurl이 없으면 cpp-httplib로 빌드) |
| 12 | 샘플 입력 데이터 | `samples/input/` (영상 4개 + 센서 CSV 3개), `config/file_input.json`, `scripts/make_sample_inputs.py` |

1~6은 `docs/DEVLOG.md` §12, 7~12는 DESIGN §16과 DEVLOG §13에 이유와 결정이 있습니다.

### 남은 것

- 실제 웹캠, 실제 RTSP 카메라로는 시험하지 못함(README §7).
- 제출 전에 이 파일을 지우거나 정리.

### 전체 코드 점검에서 남긴 문제 (DEVLOG §14)

우선순위가 높은 것은 모두 고쳤습니다. 아래는 중간·낮음으로 판단해 남긴 것입니다.

| 우선순위 | 위치 | 문제 |
|---|---|---|
| 중간 | `src/storage/SegmentRetention.cpp` (`deleteOldest`) | 센서 파일을 지울 기준이 남은 가장 오래된 영상 파일의 mtime(닫힌 시각)이라, 남겨야 할 센서 파일이나 아직 쓰는 중인 센서 파일까지 지울 수 있음. 아래 항목과 함께 고치는 것이 맞음 |
| 중간 | `src/sensor/SensorRecorder.cpp` | 센서마다 자기 첫 샘플 기준으로 세그먼트를 나눔. 영상의 `SegmentScheduler` 경계를 쓰지 않아 오래 녹화하면 번호가 밀림 |
| 중간 | `src/sync/FrameSynchronizer.cpp`, `src/capture/V4l2Device.cpp` | V4L2 드라이버 타임스탬프가 단조 시계가 아니면 부분 세트 시간 제한이 영영 지나지 않아 대기열이 커짐(실제 카메라에서만) |
| 낮음 | `src/app/AppConfig.cpp` vs `src/app/RecordingController.cpp` | 시작 설정과 원격 명령의 허용 범위가 다름(segmentSeconds 0.5 vs 1, bitrate 1,000,000 vs 50,000) |
| 낮음 | `src/app/AppConfig.cpp` | `int` 설정에 아주 큰 정수를 넣으면 잘려서 통과(`4294967396` → 100) |
| 낮음 | `src/core/PeriodicTask.cpp` | 주기가 "간격 + 작업 시간"이라 조금씩 밀림 |
| 낮음 | 입력 스레드들 | 캡처 스레드에서 예외(예: 메모리 부족)가 나면 `std::terminate` |
| 낮음 | `src/sensor/SensorRecorder.cpp` | 큐가 넘치면(DropOldest) 녹화 중지 표시가 버려질 수 있음 |

## 2. 개발 환경

- Ubuntu 22.04 (WSL2 가능). CMake 3.22 이상 필요 — Ubuntu 20.04의 3.16은 너무 오래됨.
- 빌드: `cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j`
- 실제 브로커 테스트에는 `mosquitto`, `mosquitto-clients`가 필요합니다.
- 파일·웹캠·네트워크 입력과 그 테스트에는 `ffmpeg`, libcurl 클라이언트에는 `libcurl4-openssl-dev`가 필요합니다. 없으면 ffmpeg 테스트는 건너뛰고(SKIP), 상태 보고는 cpp-httplib를 씁니다. 다른 ffmpeg를 쓰려면 `GMSL_FFMPEG=/경로/ffmpeg`.
- 샘플 입력을 다시 만들려면 `python3 scripts/make_sample_inputs.py` (libx264가 있는 ffmpeg 필요).

### 테스트

```bash
(cd build && ctest -j8 --output-on-failure)          # C++ 201개
(cd server && python3 -m unittest -q test_status_server)  # Python 25개
(cd scripts && python3 -m unittest -q test_verify_tools)   # 분석 도구 6개
python3 scripts/smoke_test.py                        # 39개
bash scripts/test_real_broker.sh                     # 28개 (TLS 빌드면 37개)
```

새니타이저:

```bash
cmake -S . -B build-asan -DGMSL_ENABLE_SANITIZERS=ON && cmake --build build-asan -j
cmake -S . -B build-tsan -DGMSL_ENABLE_TSAN=ON
setarch $(uname -m) -R cmake --build build-tsan -j    # 빌드도 setarch 필요 (아래 참고)
(cd build-tsan && TSAN_OPTIONS=halt_on_error=1 setarch $(uname -m) -R ctest -j4)
```

## 3. 알아 둘 것

- **TSan 빌드**: 빌드 중 CMake가 테스트 목록을 얻으려고 테스트 실행 파일을 돌립니다. 이때 ASLR 때문에 TSan이 "unexpected memory mapping"으로 멈추므로 빌드도 `setarch -R`로 실행해야 합니다.
- **스모크 테스트는 코어 수에 영향을 받을 수 있음**: x264 자동 스레드 수가 코어 수를 따라가서 출력 크기가 달라집니다. 저장 용량 항목은 인코더 1스레드로 고정해 해결했습니다(`87d9acf`). 크기에 기대는 검사를 추가할 때 같은 점을 주의합니다.
- **`samples/status_report.json`**: Python 테스트가 이 파일을 읽습니다. 상태 JSON 형식을 바꾸면 실제 실행으로 다시 만들어야 합니다(상태 서버를 띄우고 수집기를 25초 실행한 뒤, history에서 `state == "recording"`인 보고를 저장).
- **CI TSan**: `7e5eb20`에서 TSan 테스트가 한 번 실패했습니다. 로컬 TSan에서도 `ChannelRecovery.LinkFailureIsDetectedAndReconnected`가 한 번 실패했고 재현되지 않았습니다. 이 테스트는 정해진 시간만큼 기다린 뒤 상태를 확인했는데, TSan으로 느려진 병렬 실행에서는 그 시간을 넘길 수 있습니다. 상태가 바뀔 때까지 반복 확인하도록 바꿨습니다. 다시 실패하면 로그를 확인합니다.
- **커밋 작성자**: 기존 커밋은 모두 `Bae <soncb970118@gmail.com>`입니다. 새 PC에서도 이 이메일로 설정해야 GitHub에서 본인 기여로 표시됩니다.
