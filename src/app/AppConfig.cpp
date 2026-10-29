#include "app/AppConfig.hpp"

#include <fstream>
#include <stdexcept>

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
    if (const auto it = j.find(key); it != j.end() && !it->is_null()) field = it->get<T>();
}
const nlohmann::json& section(const nlohmann::json& j, const char* key) {
    static const nlohmann::json empty = nlohmann::json::object();
    const auto it = j.find(key);
    return it != j.end() && it->is_object() ? *it : empty;
}
void require(bool condition, const std::string& message) {
    if (!condition) throw std::invalid_argument("config: " + message);
}
}  // namespace

AppConfig AppConfig::fromJson(const nlohmann::json& j) {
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

    const auto& n = section(j, "sensors");
    read(n, "enabled", c.sensors.enabled);
    read(n, "temperatureHz", c.sensors.temperatureHz);
    read(n, "humidityHz", c.sensors.humidityHz);
    read(n, "accelerometerHz", c.sensors.accelerometerHz);

    const auto& st = section(j, "status");
    read(st, "enabled", c.status.enabled);
    read(st, "baseUrl", c.status.baseUrl);
    read(st, "intervalSec", c.status.intervalSec);
    read(st, "timeoutMs", c.status.timeoutMs);

    const auto& m = section(j, "mqtt");
    read(m, "enabled", c.mqtt.enabled);
    read(m, "host", c.mqtt.host);
    read(m, "port", c.mqtt.port);
    read(m, "keepAliveSec", c.mqtt.keepAliveSec);
    read(m, "username", c.mqtt.username);
    read(m, "password", c.mqtt.password);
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
    return {
        {"deviceId", deviceId}, {"outputDir", outputDir}, {"durationSec", durationSec}, {"logLevel", logLevel},
        {"video",
         {{"channels", video.channels}, {"width", video.width}, {"height", video.height}, {"fps", video.fps},
          {"minFps", video.minFps}, {"maxFps", video.maxFps}, {"syncMode", toString(video.syncMode)},
          {"segmentSeconds", video.segmentSeconds}, {"bitrateKbps", video.bitrateKbps}, {"preset", video.preset},
          {"tune", video.tune}, {"profile", video.profile}, {"keyintSeconds", video.keyintSeconds},
          {"encoderThreads", video.encoderThreads}, {"captureQueue", video.captureQueue},
          {"encoderQueue", video.encoderQueue}}},
        {"simulation",
         {{"jitterStdUs", simulation.jitterStdUs}, {"maxSensorOffsetUs", simulation.maxSensorOffsetUs},
          {"latencyMinMs", simulation.latencyMinMs}, {"latencyMaxMs", simulation.latencyMaxMs},
          {"dropProbability", simulation.dropProbability}, {"freeRunPpm", simulation.freeRunPpm},
          {"seed", simulation.seed}}},
        {"sync", {{"maxSkewMs", sync.maxSkewMs}, {"matchWindowMs", sync.matchWindowMs}, {"maxWaitMs", sync.maxWaitMs}}},
        {"sensors",
         {{"enabled", sensors.enabled}, {"temperatureHz", sensors.temperatureHz}, {"humidityHz", sensors.humidityHz},
          {"accelerometerHz", sensors.accelerometerHz}}},
        {"status",
         {{"enabled", status.enabled}, {"baseUrl", status.baseUrl}, {"intervalSec", status.intervalSec},
          {"timeoutMs", status.timeoutMs}}},
        {"mqtt",
         {{"enabled", mqtt.enabled}, {"host", mqtt.host}, {"port", mqtt.port}, {"keepAliveSec", mqtt.keepAliveSec},
          {"username", mqtt.username}, {"password", mqtt.password.empty() ? "" : "***"}}},
    };
}

void AppConfig::validate() const {
    require(!deviceId.empty() && deviceId.find_first_of("/+#") == std::string::npos,
            "deviceId must be non-empty and must not contain MQTT wildcards or '/'");
    require(!outputDir.empty(), "outputDir must not be empty");
    require(durationSec >= 0, "durationSec must be >= 0");
    require(video.channels >= 1 && video.channels <= 8, "video.channels must be 1..8");
    require(video.width >= 16 && video.height >= 16 && video.width % 2 == 0 && video.height % 2 == 0,
            "video.width/height must be even and >= 16");
    require(video.minFps > 0 && video.minFps <= video.maxFps, "video.minFps must be > 0 and <= maxFps");
    require(video.fps >= video.minFps && video.fps <= video.maxFps, "video.fps must be within [minFps, maxFps]");
    require(video.segmentSeconds >= 0.5, "video.segmentSeconds must be >= 0.5");
    require(video.bitrateKbps >= 100, "video.bitrateKbps must be >= 100");
    require(video.keyintSeconds > 0, "video.keyintSeconds must be > 0");
    require(video.captureQueue >= 4 && video.encoderQueue >= 2, "queues too small");
    require(simulation.latencyMinMs >= 0 && simulation.latencyMaxMs >= simulation.latencyMinMs,
            "simulation latency range invalid");
    require(simulation.latencyMaxMs < 1000.0 / video.maxFps,
            "simulation.latencyMaxMs must be shorter than one frame period");
    require(simulation.dropProbability >= 0 && simulation.dropProbability < 1, "dropProbability must be in [0,1)");
    require(sync.maxWaitMs > simulation.latencyMaxMs, "sync.maxWaitMs must exceed simulation.latencyMaxMs");
    require(sensors.temperatureHz > 0 && sensors.humidityHz > 0 && sensors.accelerometerHz > 0,
            "sensor rates must be > 0");
    require(status.intervalSec > 0, "status.intervalSec must be > 0");
    require(mqtt.port > 0 && mqtt.port < 65536, "mqtt.port out of range");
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
