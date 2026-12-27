#include "app/AppConfig.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <stdexcept>
#include <type_traits>

#include "app/RecordingLimits.hpp"
#include "capture/PixelFormat.hpp"
#include "core/Logger.hpp"
#include "net/CurlHttpClient.hpp"
#include "net/TlsStream.hpp"
#include "core/UrlRedaction.hpp"

namespace gmsl {

const char* toString(SyncMode mode) { return mode == SyncMode::Fsync ? "fsync" : "freerun"; }

SyncMode parseSyncMode(const std::string& text) {
    if (text == "fsync") return SyncMode::Fsync;
    if (text == "freerun" || text == "free-run") return SyncMode::FreeRun;
    throw std::invalid_argument("syncMode must be 'fsync' or 'freerun', got '" + text + "'");
}

namespace {
template <typename T>
void read(const nlohmann::json& j, const char* key, T& field) {
    const auto it = j.find(key);
    if (it == j.end() || it->is_null()) return;
    if constexpr (std::is_integral_v<T> && !std::is_same_v<T, bool>) {
        // nlohmann would silently truncate 3.9 to 3 and wrap -1 into a huge size_t.
        if (!it->is_number_integer()) throw std::invalid_argument(std::string("config: ") + key + " must be an integer");
        if (std::is_unsigned_v<T> && !it->is_number_unsigned())
            throw std::invalid_argument(std::string("config: ") + key + " must not be negative");
        // ...and wrap a number too big for the field: 4294967396 became 100 in an int.
        const bool fits = it->is_number_unsigned()
                              ? it->template get<std::uint64_t>() <= static_cast<std::uint64_t>(std::numeric_limits<T>::max())
                              : it->template get<std::int64_t>() >= static_cast<std::int64_t>(std::numeric_limits<T>::min()) &&
                                    it->template get<std::int64_t>() <= static_cast<std::int64_t>(std::numeric_limits<T>::max());
        if (!fits) throw std::invalid_argument(std::string("config: ") + key + " is out of range");
    }
    field = it->template get<T>();
}

const nlohmann::json& section(const nlohmann::json& j, const char* key) {
    static const nlohmann::json empty = nlohmann::json::object();
    const auto it = j.find(key);
    if (it == j.end()) return empty;
    if (!it->is_object()) throw std::invalid_argument(std::string("config: ") + key + " must be an object");
    return *it;
}

/// A misspelled key would otherwise silently leave the default in effect.
void rejectUnknownKeys(const nlohmann::json& j, const std::string& where, std::initializer_list<const char*> known) {
    for (const auto& item : j.items()) {
        const bool ok = std::any_of(known.begin(), known.end(), [&](const char* k) { return item.key() == k; });
        if (!ok) throw std::invalid_argument("config: unknown key '" + where + item.key() + "'");
    }
}

void require(bool condition, const std::string& message) {
    if (!condition) throw std::invalid_argument("config: " + message);
}

bool inRange(double v, double lo, double hi) { return std::isfinite(v) && v >= lo && v <= hi; }

/// A topic to publish or subscribe to exactly: no wildcards, no NUL. Empty = disabled.
bool isPlainTopic(const std::string& topic) {
    return topic.size() <= 256 && topic.find_first_of(std::string("#+\0", 3)) == std::string::npos;
}

bool isValidDeviceId(const std::string& id) {
    // Same pattern as DeviceId in server/openapi.yaml; also safe in MQTT topics.
    return !id.empty() && id.size() <= 64 && std::all_of(id.begin(), id.end(), [](unsigned char c) {
        return std::isalnum(c) || c == '.' || c == '_' || c == '-';
    });
}
}  // namespace

AppConfig AppConfig::fromJson(const nlohmann::json& j) {
    if (!j.is_object()) throw std::invalid_argument("config: top level must be an object");
    rejectUnknownKeys(j, "", {"deviceId", "outputDir", "durationSec", "logLevel", "video", "simulation", "sync", "sensors",
                              "status", "mqtt", "health", "storage", "metrics"});
    rejectUnknownKeys(section(j, "metrics"), "metrics.", {"enabled", "bindAddress", "port"});
    rejectUnknownKeys(section(section(j, "mqtt"), "tls"), "mqtt.tls.", {"enabled", "caFile", "certFile", "keyFile", "verifyPeer"});
    rejectUnknownKeys(section(j, "storage"), "storage.", {"maxTotalMB", "minFreeMB"});
    rejectUnknownKeys(section(j, "health"), "health.", {"enabled", "stallTimeoutMs", "reconnectMinMs", "reconnectMaxMs"});
    rejectUnknownKeys(section(j, "video"), "video.",
                      {"channels", "width", "height", "fps", "minFps", "maxFps", "syncMode", "segmentSeconds", "bitrateKbps",
                       "preset", "tune", "profile", "keyintSeconds", "encoderThreads", "captureQueue", "encoderQueue",
                       "container", "backend", "v4l2Devices", "v4l2PixelFormat", "inputs", "loop", "ffmpegPath",
                       "webcamFormat"});
    rejectUnknownKeys(section(j, "simulation"), "simulation.",
                      {"jitterStdUs", "maxSensorOffsetUs", "latencyMinMs", "latencyMaxMs", "dropProbability", "freeRunPpm", "seed"});
    rejectUnknownKeys(section(j, "sync"), "sync.", {"maxSkewMs", "matchWindowMs", "maxWaitMs", "dropOutOfSpec"});
    rejectUnknownKeys(section(j, "sensors"), "sensors.", {"enabled", "temperatureHz", "humidityHz", "accelerometerHz", "source",
                                                          "temperatureCsv", "humidityCsv", "accelerationCsv", "loop"});
    rejectUnknownKeys(section(j, "status"), "status.", {"enabled", "baseUrl", "intervalSec", "allowShortInterval", "timeoutMs",
                                                    "authToken", "caFile"});
    rejectUnknownKeys(section(j, "mqtt"), "mqtt.", {"enabled", "host", "port", "keepAliveSec", "username", "password", "tls",
                                                    "controlTopic", "statusTopic", "statusIntervalSec"});

    AppConfig c;
    read(j, "deviceId", c.deviceId);
    read(j, "outputDir", c.outputDir);
    read(j, "durationSec", c.durationSec);
    read(j, "logLevel", c.logLevel);

    const auto& v = section(j, "video");
    read(v, "channels", c.video.channels);
    read(v, "width", c.video.width);
    read(v, "height", c.video.height);
    read(v, "fps", c.video.fps);
    read(v, "minFps", c.video.minFps);
    read(v, "maxFps", c.video.maxFps);
    if (v.contains("syncMode")) c.video.syncMode = parseSyncMode(v.at("syncMode").get<std::string>());
    read(v, "segmentSeconds", c.video.segmentSeconds);
    read(v, "bitrateKbps", c.video.bitrateKbps);
    read(v, "preset", c.video.preset);
    read(v, "tune", c.video.tune);
    read(v, "profile", c.video.profile);
    read(v, "keyintSeconds", c.video.keyintSeconds);
    read(v, "encoderThreads", c.video.encoderThreads);
    read(v, "captureQueue", c.video.captureQueue);
    read(v, "encoderQueue", c.video.encoderQueue);
    read(v, "container", c.video.container);
    read(v, "backend", c.video.backend);
    read(v, "v4l2Devices", c.video.v4l2Devices);
    read(v, "v4l2PixelFormat", c.video.v4l2PixelFormat);
    read(v, "inputs", c.video.inputs);
    read(v, "loop", c.video.loop);
    read(v, "ffmpegPath", c.video.ffmpegPath);
    read(v, "webcamFormat", c.video.webcamFormat);

    const auto& s = section(j, "simulation");
    read(s, "jitterStdUs", c.simulation.jitterStdUs);
    read(s, "maxSensorOffsetUs", c.simulation.maxSensorOffsetUs);
    read(s, "latencyMinMs", c.simulation.latencyMinMs);
    read(s, "latencyMaxMs", c.simulation.latencyMaxMs);
    read(s, "dropProbability", c.simulation.dropProbability);
    read(s, "freeRunPpm", c.simulation.freeRunPpm);
    read(s, "seed", c.simulation.seed);

    const auto& y = section(j, "sync");
    read(y, "maxSkewMs", c.sync.maxSkewMs);
    read(y, "matchWindowMs", c.sync.matchWindowMs);
    read(y, "maxWaitMs", c.sync.maxWaitMs);
    read(y, "dropOutOfSpec", c.sync.dropOutOfSpec);

    const auto& n = section(j, "sensors");
    read(n, "enabled", c.sensors.enabled);
    read(n, "temperatureHz", c.sensors.temperatureHz);
    read(n, "humidityHz", c.sensors.humidityHz);
    read(n, "accelerometerHz", c.sensors.accelerometerHz);
    read(n, "source", c.sensors.source);
    read(n, "temperatureCsv", c.sensors.temperatureCsv);
    read(n, "humidityCsv", c.sensors.humidityCsv);
    read(n, "accelerationCsv", c.sensors.accelerationCsv);
    read(n, "loop", c.sensors.loop);

    const auto& st = section(j, "status");
    read(st, "enabled", c.status.enabled);
    read(st, "baseUrl", c.status.baseUrl);
    read(st, "intervalSec", c.status.intervalSec);
    read(st, "allowShortInterval", c.status.allowShortInterval);
    read(st, "timeoutMs", c.status.timeoutMs);
    read(st, "authToken", c.status.authToken);
    read(st, "caFile", c.status.caFile);

    const auto& m = section(j, "mqtt");
    read(m, "enabled", c.mqtt.enabled);
    read(m, "host", c.mqtt.host);
    read(m, "port", c.mqtt.port);
    read(m, "keepAliveSec", c.mqtt.keepAliveSec);
    read(m, "username", c.mqtt.username);
    read(m, "password", c.mqtt.password);
    read(m, "controlTopic", c.mqtt.controlTopic);
    read(m, "statusTopic", c.mqtt.statusTopic);
    read(m, "statusIntervalSec", c.mqtt.statusIntervalSec);
    const auto& t = section(m, "tls");
    read(t, "enabled", c.mqtt.tls.enabled);
    read(t, "caFile", c.mqtt.tls.caFile);
    read(t, "certFile", c.mqtt.tls.certFile);
    read(t, "keyFile", c.mqtt.tls.keyFile);
    read(t, "verifyPeer", c.mqtt.tls.verifyPeer);

    const auto& p = section(j, "metrics");
    read(p, "enabled", c.metrics.enabled);
    read(p, "bindAddress", c.metrics.bindAddress);
    read(p, "port", c.metrics.port);

    const auto& h = section(j, "health");
    if (c.video.backend == "webcam" || c.video.backend == "network" || c.video.backend == "v4l2") {
        // The first frame of a real input can take a second or more (a UVC camera starting
        // its stream, ffmpeg waiting for a keyframe). With the simulation's defaults it would
        // be reopened before that frame, every time, and never record anything.
        c.health.stallTimeoutMs = HealthConfig::kLiveStallTimeoutMs;
        c.health.reconnectMaxMs = HealthConfig::kLiveReconnectMaxMs;
    }
    read(h, "enabled", c.health.enabled);
    read(h, "stallTimeoutMs", c.health.stallTimeoutMs);
    read(h, "reconnectMinMs", c.health.reconnectMinMs);
    read(h, "reconnectMaxMs", c.health.reconnectMaxMs);

    const auto& d = section(j, "storage");
    read(d, "maxTotalMB", c.storage.maxTotalMB);
    read(d, "minFreeMB", c.storage.minFreeMB);
    return c;
}

AppConfig AppConfig::loadFile(const std::filesystem::path& path) {
    std::ifstream in(path);
    if (!in) throw std::runtime_error("cannot open config file " + path.string());
    try {
        return fromJson(nlohmann::json::parse(in, nullptr, true, /*ignore_comments*/ true));
    } catch (const nlohmann::json::exception& e) {
        throw std::runtime_error("config " + path.string() + ": " + e.what());
    }
}

nlohmann::json AppConfig::toJson() const {
    // Written to files and shown on the terminal, so nothing secret may be left in it.
    std::vector<std::string> inputs;
    for (const auto& input : video.inputs) inputs.push_back(redactUrls(input));
    return {
        {"deviceId", deviceId}, {"outputDir", outputDir}, {"durationSec", durationSec}, {"logLevel", logLevel},
        {"video",
         {{"channels", video.channels}, {"width", video.width}, {"height", video.height}, {"fps", video.fps},
          {"minFps", video.minFps}, {"maxFps", video.maxFps}, {"syncMode", toString(video.syncMode)},
          {"segmentSeconds", video.segmentSeconds}, {"bitrateKbps", video.bitrateKbps}, {"preset", video.preset},
          {"tune", video.tune}, {"profile", video.profile}, {"keyintSeconds", video.keyintSeconds},
          {"encoderThreads", video.encoderThreads}, {"captureQueue", video.captureQueue},
          {"encoderQueue", video.encoderQueue}, {"container", video.container}, {"backend", video.backend},
          {"v4l2Devices", video.v4l2Devices}, {"v4l2PixelFormat", video.v4l2PixelFormat}, {"inputs", inputs},
          {"loop", video.loop}, {"ffmpegPath", video.ffmpegPath},
          {"webcamFormat", video.webcamFormat}}},
        {"metrics", {{"enabled", metrics.enabled}, {"bindAddress", metrics.bindAddress}, {"port", metrics.port}}},
        {"storage", {{"maxTotalMB", storage.maxTotalMB}, {"minFreeMB", storage.minFreeMB}}},
        {"simulation",
         {{"jitterStdUs", simulation.jitterStdUs}, {"maxSensorOffsetUs", simulation.maxSensorOffsetUs},
          {"latencyMinMs", simulation.latencyMinMs}, {"latencyMaxMs", simulation.latencyMaxMs},
          {"dropProbability", simulation.dropProbability}, {"freeRunPpm", simulation.freeRunPpm},
          {"seed", simulation.seed}}},
        {"sync", {{"maxSkewMs", sync.maxSkewMs}, {"matchWindowMs", sync.matchWindowMs}, {"maxWaitMs", sync.maxWaitMs},
                  {"dropOutOfSpec", sync.dropOutOfSpec}}},
        {"sensors",
         {{"enabled", sensors.enabled}, {"temperatureHz", sensors.temperatureHz}, {"humidityHz", sensors.humidityHz},
          {"accelerometerHz", sensors.accelerometerHz}, {"source", sensors.source},
          {"temperatureCsv", sensors.temperatureCsv}, {"humidityCsv", sensors.humidityCsv},
          {"accelerationCsv", sensors.accelerationCsv}, {"loop", sensors.loop}}},
        {"status",
         {{"enabled", status.enabled}, {"baseUrl", redactUrls(status.baseUrl)}, {"intervalSec", status.intervalSec},
          {"allowShortInterval", status.allowShortInterval}, {"timeoutMs", status.timeoutMs}, {"authToken", status.authToken.empty() ? "" : "***"}, {"caFile", status.caFile}}},
        {"mqtt",
         {{"enabled", mqtt.enabled}, {"host", mqtt.host}, {"port", mqtt.port}, {"keepAliveSec", mqtt.keepAliveSec},
          {"username", mqtt.username}, {"password", mqtt.password.empty() ? "" : "***"},
          {"controlTopic", mqtt.controlTopic}, {"statusTopic", mqtt.statusTopic},
          {"statusIntervalSec", mqtt.statusIntervalSec},
          {"tls",
           {{"enabled", mqtt.tls.enabled}, {"caFile", mqtt.tls.caFile}, {"certFile", mqtt.tls.certFile},
            {"keyFile", mqtt.tls.keyFile}, {"verifyPeer", mqtt.tls.verifyPeer}}}}},
        {"health",
         {{"enabled", health.enabled}, {"stallTimeoutMs", health.stallTimeoutMs},
          {"reconnectMinMs", health.reconnectMinMs}, {"reconnectMaxMs", health.reconnectMaxMs}}},
    };
}

void AppConfig::validate() const {
    require(isValidDeviceId(deviceId), "deviceId must be 1-64 characters of A-Z a-z 0-9 . _ -");
    require(!outputDir.empty(), "outputDir must not be empty");
    require(inRange(durationSec, 0, 1e9), "durationSec must be within [0, 1e9]");
    require(Logger::parseLevel(logLevel).has_value(), "logLevel must be debug, info, warn or error");
    require(video.channels >= 1 && video.channels <= 8, "video.channels must be 1..8");
    require(video.width >= 16 && video.height >= 16 && video.width % 2 == 0 && video.height % 2 == 0,
            "video.width/height must be even and >= 16");
    require(video.width <= 8192 && video.height <= 8192, "video.width/height must be <= 8192");
    require(inRange(video.minFps, 1, 240) && inRange(video.maxFps, video.minFps, 240),
            "video.minFps/maxFps must satisfy 1 <= minFps <= maxFps <= 240");
    require(inRange(video.fps, video.minFps, video.maxFps), "video.fps must be within [minFps, maxFps]");
    // Same ranges as the remote commands (RecordingLimits.hpp).
    require(inRange(video.segmentSeconds, limits::kMinSegmentSec, limits::kMaxSegmentSec),
            "video.segmentSeconds must be within [0.5, 3600]");
    require(video.bitrateKbps >= limits::kMinBitrateKbps && video.bitrateKbps <= limits::kMaxBitrateKbps,
            "video.bitrateKbps must be within [100, 50000]");
    require(inRange(video.keyintSeconds, 0.01, 60), "video.keyintSeconds must be within [0.01, 60]");
    require(video.encoderThreads >= 0 && video.encoderThreads <= 64, "video.encoderThreads must be within [0, 64]");
    require(video.captureQueue >= 4 && video.captureQueue <= 4096, "video.captureQueue must be within [4, 4096]");
    require(video.encoderQueue >= 2 && video.encoderQueue <= 1024, "video.encoderQueue must be within [2, 1024]");
    require(video.container == "h264" || video.container == "mp4", "video.container must be 'h264' or 'mp4'");
    const bool ffmpegBackend = video.backend == "file" || video.backend == "webcam" || video.backend == "network";
    require(video.backend == "simulated" || video.backend == "v4l2" || ffmpegBackend,
            "video.backend must be simulated, v4l2, file, webcam or network");
    if (ffmpegBackend) {
        require(video.inputs.size() == static_cast<std::size_t>(video.channels),
                "video.inputs needs one input per channel");
        require(std::none_of(video.inputs.begin(), video.inputs.end(), [](const std::string& s) { return s.empty(); }),
                "video.inputs must not be empty");
        require(!video.ffmpegPath.empty(), "video.ffmpegPath must not be empty");
        // A plain name: it is one argument when ffmpeg reads the webcam and must not read as an option.
        require(std::all_of(video.webcamFormat.begin(), video.webcamFormat.end(),
                            [](unsigned char ch) { return std::isalnum(ch) || ch == '_'; }),
                "video.webcamFormat must be a format name such as 'mjpeg', or empty");
    }
    require(sensors.source == "simulated" || sensors.source == "csv", "sensors.source must be 'simulated' or 'csv'");
    if (sensors.enabled && sensors.source == "csv")
        require(!(sensors.temperatureCsv.empty() && sensors.humidityCsv.empty() && sensors.accelerationCsv.empty()),
                "sensors.source 'csv' needs at least one of temperatureCsv, humidityCsv, accelerationCsv");
    if (video.backend == "v4l2") {
        require(video.v4l2Devices.size() == static_cast<std::size_t>(video.channels),
                "video.v4l2Devices needs one device per channel");
        parsePixelFormat(video.v4l2PixelFormat);
    }
    const bool https = status.baseUrl.rfind("https://", 0) == 0;
    require(!(https && status.enabled) || net::tlsAvailable() || CurlHttpClient::available(),
            "https needs a build with libcurl or -DGMSL_ENABLE_TLS=ON");
    require(!mqtt.tls.enabled || net::tlsAvailable(), "mqtt.tls needs a build with -DGMSL_ENABLE_TLS=ON");
    require(mqtt.tls.certFile.empty() == mqtt.tls.keyFile.empty(), "mqtt.tls.certFile and keyFile go together");
    require(std::none_of(status.authToken.begin(), status.authToken.end(), [](unsigned char c) { return std::iscntrl(c); }),
            "status.authToken must not contain control characters");
    require(metrics.port >= 0 && metrics.port < 65536, "metrics.port out of range");
    require(storage.maxTotalMB <= 1ULL << 40 && storage.minFreeMB <= 1ULL << 40, "storage limits out of range");
    require(inRange(simulation.jitterStdUs, 0, 1e5) && inRange(simulation.maxSensorOffsetUs, 0, 1e5),
            "simulation jitter/offset must be within [0, 100000] us");
    require(inRange(simulation.latencyMinMs, 0, 1000) && inRange(simulation.latencyMaxMs, simulation.latencyMinMs, 1000),
            "simulation latency range invalid");
    require(simulation.latencyMaxMs < 1000.0 / video.maxFps,
            "simulation.latencyMaxMs must be shorter than one frame period");
    require(inRange(simulation.dropProbability, 0, 0.999), "dropProbability must be in [0,1)");
    require(inRange(simulation.freeRunPpm, 0, 1e5), "simulation.freeRunPpm must be within [0, 100000]");
    require(inRange(sync.maxSkewMs, 0.001, 1000) && inRange(sync.matchWindowMs, 0.001, 1000),
            "sync.maxSkewMs/matchWindowMs out of range");
    require(inRange(sync.maxWaitMs, 0, 60000) && sync.maxWaitMs > simulation.latencyMaxMs,
            "sync.maxWaitMs must exceed simulation.latencyMaxMs");
    require(inRange(sensors.temperatureHz, 0.001, 10000) && inRange(sensors.humidityHz, 0.001, 10000) &&
                inRange(sensors.accelerometerHz, 0.001, 10000),
            "sensor rates must be within [0.001, 10000] Hz");
    if (status.allowShortInterval)
        require(inRange(status.intervalSec, 0.01, StatusConfig::kMaxIntervalSec),
                "status.intervalSec must be within [0.01, 30] (allowShortInterval)");
    else
        require(inRange(status.intervalSec, StatusConfig::kMinIntervalSec, StatusConfig::kMaxIntervalSec),
                "status.intervalSec must be within [20, 30]");
    require(status.timeoutMs >= 1 && status.timeoutMs <= 600000, "status.timeoutMs must be within [1, 600000]");
    require(mqtt.port > 0 && mqtt.port < 65536, "mqtt.port out of range");
    require(mqtt.keepAliveSec >= 0 && mqtt.keepAliveSec <= 65535, "mqtt.keepAliveSec must be within [0, 65535]");
    require(isPlainTopic(mqtt.controlTopic) && isPlainTopic(mqtt.statusTopic),
            "mqtt.controlTopic/statusTopic must not contain wildcards (# +)");
    require(mqtt.controlTopic.empty() || mqtt.controlTopic != mqtt.statusTopic,
            "mqtt.controlTopic and statusTopic must differ");
    require(inRange(mqtt.statusIntervalSec, 0.1, 3600), "mqtt.statusIntervalSec must be within [0.1, 3600]");
    // A slower timeout only delays detection; a timeout under two frame periods
    // would report healthy channels as down.
    require(inRange(health.stallTimeoutMs, 2000.0 / video.minFps, 3600000),
            "health.stallTimeoutMs must be at least two frame periods at minFps");
    require(inRange(health.reconnectMinMs, 1, 3600000) && inRange(health.reconnectMaxMs, health.reconnectMinMs, 3600000),
            "health.reconnectMinMs/reconnectMaxMs must satisfy 1 <= min <= max");
    syncConfig().validate(video.maxFps);
}

SyncConfig AppConfig::syncConfig() const {
    SyncConfig s;
    s.channelCount = video.channels;
    s.matchWindowNs = msToNs(sync.matchWindowMs);
    s.maxSkewNs = msToNs(sync.maxSkewMs);
    s.maxWaitNs = msToNs(sync.maxWaitMs);
    return s;
}

}  // namespace gmsl
