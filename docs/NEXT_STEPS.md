# 이어서 할 일 (작업 인수인계)

다른 PC에서 작업을 이어 가기 위한 메모입니다. 제출 전에 지우거나 정리합니다.

- 제출 기한: **2026-12-31** (연장됨)
- 마지막 상태: `main` = `87d9acf`, CI 전부 통과

## 1. 과제 명세 대조 결과

과제 PDF(StradVision 시스템 개발자 역량 평가)를 항목별로 코드와 대조해 12개의 차이를 찾았습니다.

### 완료 (1~6)

| # | 명세 | 구현 위치 |
|---|---|---|
| 1 | 서버 `POST /control` → MQTT로 장치에 전달 | `server/status_server.py`, `server/mqtt_control.py` |
| 2 | 서버 `GET /status` (저장 파일 목록 포함) | `server/status_server.py`, `src/storage/RecentSegments.*` |
| 3 | 상태 POST 간격 20~30초 | `src/app/AppConfig.*` (`status.allowShortInterval`은 테스트 전용) |
| 4 | MQTT `video/status` 발행, `video/control` 구독 | `src/net/MqttControlChannel.*`, `src/core/PeriodicTask.*` |
| 5 | 상태 JSON `channel_status`, `sync_status{max_offset_ms, locked}`, `sensor_status` | `src/app/StatusAggregator.cpp`, `src/sync/SyncMonitor.*` |
| 6 | 인터페이스 이름 `IVideoSource`, `ISensorSource` | `src/capture/IVideoSource.hpp`, `src/sensor/ISensorSource.hpp` |

자세한 이유와 결정은 `docs/DEVLOG.md` §12에 있습니다.

### 남은 것 (7~12, 아직 시작 안 함)

| # | 명세 | 현재 상태 |
|---|---|---|
| 7 | `IVideoSource` 구현: `FileVideoSource`, `WebcamVideoSource`, `NetworkStreamVideoSource` | 시뮬레이터(`SimulatedGmslCamera`)와 V4L2(`DeviceCamera`)만 있음 |
| 8 | `ISensorSource` 구현: `CsvSensorSource` (CSV 파일 재생) | 시뮬레이션 센서만 있음 |
| 9 | `std::future` / `std::promise` 사용 | 쓰지 않음 |
| 10 | 저장 전용 스레드 분리 | 인코딩과 파일 기록이 채널 레코더 스레드 하나에서 함께 실행됨 |
| 11 | HTTP 클라이언트로 libcurl 사용 | 직접 구현한 HTTP 클라이언트(`IHttpClient`) 사용 |
| 12 | 샘플 입력 데이터 (영상 파일, 센서 CSV 등) | 출력 샘플만 `samples/`에 있음 |

7·8·12는 같이 하는 것이 자연스럽습니다(파일 입력 소스와 그 입력 샘플).

## 2. 개발 환경

- Ubuntu 22.04 (WSL2 가능). CMake 3.22 이상 필요 — Ubuntu 20.04의 3.16은 너무 오래됨.
- 빌드: `cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j`
- 실제 브로커 테스트에는 `mosquitto`, `mosquitto-clients`가 필요합니다.

### 테스트

```bash
(cd build && ctest -j8 --output-on-failure)          # C++ 152개
(cd server && python3 -m unittest -q test_status_server)  # Python 25개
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
