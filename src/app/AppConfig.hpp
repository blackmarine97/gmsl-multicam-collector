#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "capture/SimulatedGmslCamera.hpp"
#include "sync/FrameSynchronizer.hpp"

namespace gmsl {

struct VideoConfig {
    int channels{4};
    int width{1920};
    int height{1080};
    double fps{30.0};
    double minFps{20.0};
    double maxFps{30.0};
    SyncMode syncMode{SyncMode::Fsync};
    double segmentSeconds{10.0};
    int bitrateKbps{4000};
    std::string preset{"ultrafast"};
    std::string tune{"zerolatency"};
    std::string profile{"high"};
    double keyintSeconds{1.0};
    int encoderThreads{0};
    std::size_t captureQueue{64};
    std::size_t encoderQueue{30};
    std::string container{"h264"};  // h264 | mp4
    // simulated | v4l2 | file | webcam | network
    std::string backend{"simulated"};
    // file / webcam / network: one input per channel (file path, /dev/videoN, or URL). ffmpeg
    // decodes files and streams; OpenCV reads webcams (ffmpeg in a build without it).
    std::vector<std::string> inputs;
    bool loop{true};  // file: start again at the end
    std::string ffmpegPath{"ffmpeg"};
    // webcam: the format asked of the camera, mjpeg or yuyv422.
    // MJPEG by default: raw YUYV at HD sizes is limited to a few fps by USB 2 bandwidth.
    // "" leaves it to the camera.
    std::string webcamFormat{"mjpeg"};
    std::vector<std::string> v4l2Devices;  // one per channel, when backend is v4l2
    std::string v4l2PixelFormat{"uyvy"};   // uyvy | yuyv | nv12
};

struct SimulationConfig {
    double jitterStdUs{150.0};
    double maxSensorOffsetUs{300.0};
    double latencyMinMs{3.0};
    double latencyMaxMs{15.0};
    double dropProbability{0.0005};
    double freeRunPpm{50.0};
    std::uint64_t seed{42};
};

struct SyncSettings {
    double maxSkewMs{2.0};
    double matchWindowMs{10.0};
    double maxWaitMs{100.0};
    bool dropOutOfSpec{false};  // leave sets over maxSkewMs out of the recording
};

struct SensorConfig {
    bool enabled{true};
    double temperatureHz{1.0};
    double humidityHz{1.0};
    double accelerometerHz{100.0};
    std::string source{"simulated"};  // simulated | csv
    // csv: recorded data per sensor type (see CsvSensorSource); a type without a file is left out.
    std::string temperatureCsv;
    std::string humidityCsv;
    std::string accelerationCsv;
    bool loop{true};
};

struct StatusConfig {
    bool enabled{true};
    std::string baseUrl{"http://localhost:8080"};
    // The assignment requires one report every 20-30 s.
    static constexpr double kMinIntervalSec = 20.0;
    static constexpr double kMaxIntervalSec = 30.0;
    double intervalSec{20.0};
    /// Lets tests and demos report faster than kMinIntervalSec. Never set in production.
    bool allowShortInterval{false};
    int timeoutMs{2000};
    std::string authToken;  // sent as a bearer token when not empty
    std::string caFile;     // https only; empty = system trust store
};

struct MqttTlsConfig {
    bool enabled{false};
    std::string caFile;    // empty = system trust store
    std::string certFile;  // client certificate (optional)
    std::string keyFile;
    bool verifyPeer{true};
};

struct MetricsConfig {
    bool enabled{false};
    std::string bindAddress{"127.0.0.1"};
    int port{9100};  // 0 = any free port
};

struct MqttConfig {
    bool enabled{true};
    std::string host{"localhost"};
    int port{1883};
    int keepAliveSec{30};
    std::string username;
    std::string password;
    MqttTlsConfig tls;
    // Topics named in the assignment, next to the per-device gmsl/<deviceId>/... topics.
    // Empty disables one. Several collectors on one broker need different topics.
    std::string controlTopic{"video/control"};
    std::string statusTopic{"video/status"};
    double statusIntervalSec{5.0};
};

struct HealthConfig {
    bool enabled{true};
    // Defaults for the simulated GMSL links; fromJson() uses the kLive ones for v4l2, webcam and network inputs.
    static constexpr double kLiveStallTimeoutMs = 3000.0;
    static constexpr double kLiveReconnectMaxMs = 10000.0;
    double stallTimeoutMs{500.0};
    double reconnectMinMs{200.0};
    double reconnectMaxMs{1000.0};
};

struct StorageConfig {
    std::uint64_t maxTotalMB{0};  // 0 = unlimited
    std::uint64_t minFreeMB{0};   // 0 = do not check
};

/// Whole application configuration. Every field has a default, so a config
/// file only needs to contain what differs (see config/default.json).
struct AppConfig {
    std::string deviceId{"gmsl-sim-01"};
    std::string outputDir{"output"};
    double durationSec{0.0};  // 0 = run until SIGINT/SIGTERM
    std::string logLevel{"info"};
    VideoConfig video;
    SimulationConfig simulation;
    SyncSettings sync;
    SensorConfig sensors;
    StatusConfig status;
    MqttConfig mqtt;
    HealthConfig health;
    StorageConfig storage;
    MetricsConfig metrics;

    static AppConfig fromJson(const nlohmann::json& j);
    static AppConfig loadFile(const std::filesystem::path& path);
    nlohmann::json toJson() const;

    /// Throws std::invalid_argument with a precise message on any bad value.
    void validate() const;
    SyncConfig syncConfig() const;
};

const char* toString(SyncMode mode);
SyncMode parseSyncMode(const std::string& text);

}  // namespace gmsl
