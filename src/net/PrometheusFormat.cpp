#include "net/PrometheusFormat.hpp"

#include <map>
#include <sstream>
#include <vector>

namespace gmsl {
namespace {

using Labels = std::vector<std::pair<std::string, std::string>>;

std::string escapeLabel(const std::string& value) {
    std::string out;
    for (char c : value) {
        if (c == '\\' || c == '"') {
            out += '\\';
            out += c;
        } else if (c == '\n') {
            out += "\\n";
        } else {
            out += c;
        }
    }
    return out;
}

/// The format requires all samples of a metric to be one contiguous group.
class Exposition {
public:
    void add(const std::string& name, const char* type, const char* help, const Labels& labels, double value) {
        Family& family = families_[name];
        family.type = type;
        family.help = help;
        addSample(family, name, labels, value);
    }
    /// A histogram family's samples use suffixed names under one family name.
    void addHistogramSample(const std::string& family, const std::string& sample, const char* help, const Labels& labels,
                            double value) {
        Family& f = families_[family];
        f.type = "histogram";
        f.help = help;
        addSample(f, sample, labels, value);
    }
    std::string str() const {
        std::ostringstream os;
        for (const auto& [name, family] : families_) {
            os << "# HELP " << name << ' ' << family.help << "\n# TYPE " << name << ' ' << family.type << '\n';
            for (const auto& line : family.samples) os << line << '\n';
        }
        return os.str();
    }

private:
    struct Family {
        std::string type;
        std::string help;
        std::vector<std::string> samples;
    };

    static void addSample(Family& family, const std::string& name, const Labels& labels, double value) {
        std::ostringstream os;
        os << name;
        if (!labels.empty()) {
            os << '{';
            for (std::size_t i = 0; i < labels.size(); ++i)
                os << (i ? "," : "") << labels[i].first << "=\"" << escapeLabel(labels[i].second) << '"';
            os << '}';
        }
        os.precision(12);
        os << ' ' << value;
        family.samples.push_back(os.str());
    }

    std::map<std::string, Family> families_;
};

double num(const nlohmann::json& j, const char* key) {
    const auto it = j.find(key);
    return it != j.end() && it->is_number() ? it->get<double>() : 0.0;
}

}  // namespace

std::string renderPrometheus(const nlohmann::json& status) {
    Exposition m;
    const std::string device = status.value("deviceId", "");
    const Labels dev{{"device", device}};
    constexpr const char* kCounter = "counter";
    constexpr const char* kGauge = "gauge";

    m.add("gmsl_up", kGauge, "1 while the collector is running", dev, 1);
    m.add("gmsl_uptime_seconds", kGauge, "Seconds since start", dev, num(status, "uptimeSec"));
    m.add("gmsl_recording", kGauge, "1 while segments are being written", dev, status.value("state", "") == "recording" ? 1 : 0);

    const auto& video = status.at("video");
    m.add("gmsl_target_fps", kGauge, "Configured capture frame rate", dev, num(video, "targetFps"));
    m.add("gmsl_current_segment", kGauge, "Index of the segment being written", dev, num(video, "currentSegmentIndex"));

    for (const auto& ch : video.at("channels")) {
        const Labels l{{"device", device}, {"channel", std::to_string(ch.value("channel", -1))}};
        m.add("gmsl_channel_fps", kGauge, "Measured frame rate", l, num(ch, "fps"));
        m.add("gmsl_channel_bitrate_kbps", kGauge, "Measured encoder output", l, num(ch, "bitrateKbps"));
        m.add("gmsl_encode_duration_ms", kGauge, "Average encode time per frame", l, num(ch, "avgEncodeMs"));
        m.add("gmsl_encoder_queue_depth", kGauge, "Frames waiting for the encoder", l, num(ch, "encoderQueueDepth"));
        m.add("gmsl_frames_delivered_total", kCounter, "Frames that reached the host", l, num(ch, "framesDelivered"));
        m.add("gmsl_frames_lost_total", kCounter, "Frames lost on the link", l, num(ch, "framesLost"));
        m.add("gmsl_frames_encoded_total", kCounter, "Frames encoded", l, num(ch, "framesEncoded"));
        m.add("gmsl_bytes_written_total", kCounter, "Bytes of encoded video", l, num(ch, "bytesWritten"));
        m.add("gmsl_recording_errors_total", kCounter, "Encode or write failures", l, num(ch, "errors"));
        if (const auto health = ch.find("health"); health != ch.end()) {
            m.add("gmsl_channel_up", kGauge, "1 when frames are arriving", l, health->value("state", "") == "healthy" ? 1 : 0);
            m.add("gmsl_channel_stalls_total", kCounter, "Times the channel stopped delivering", l, num(*health, "stallEvents"));
            m.add("gmsl_channel_reconnect_attempts_total", kCounter, "Reconnect attempts", l, num(*health, "reconnectAttempts"));
            m.add("gmsl_channel_recoveries_total", kCounter, "Successful recoveries", l, num(*health, "recoveries"));
            m.add("gmsl_channel_downtime_ms_total", kCounter, "Time in closed outages", l, num(*health, "totalDowntimeMs"));
        }
    }

    const auto& sync = status.at("sync");
    m.add("gmsl_sync_sets_total", kCounter, "Synchronized sets", {{"device", device}, {"kind", "complete"}}, num(sync, "completeSets"));
    m.add("gmsl_sync_sets_total", kCounter, "Synchronized sets", {{"device", device}, {"kind", "partial"}}, num(sync, "partialSets"));
    m.add("gmsl_sync_out_of_spec_total", kCounter, "Complete sets over the skew limit", dev, num(sync, "outOfSpecSets"));
    m.add("gmsl_sync_skew_limit_us", kGauge, "Allowed inter-channel skew", dev, num(sync, "thresholdUs"));
    m.add("gmsl_sync_skew_max_us", kGauge, "Largest inter-channel skew so far", dev, num(sync, "maxSkewUs"));
    m.add("gmsl_sync_late_frames_total", kCounter, "Frames that arrived after their set closed", dev, num(sync, "lateFrames"));
    m.add("gmsl_sync_input_dropped_total", kCounter, "Frames dropped by the capture queue (overload)", dev, num(sync, "inputDropped"));

    if (const auto buckets = sync.find("skewHistogramUs"); buckets != sync.end()) {
        constexpr const char* kFamily = "gmsl_sync_skew_us";
        constexpr const char* kHelp = "Inter-channel skew of complete sets";
        for (const auto& b : *buckets) {
            m.addHistogramSample(kFamily, "gmsl_sync_skew_us_bucket", kHelp,
                                 {{"device", device}, {"le", std::to_string(b.value("le", 0))}}, num(b, "count"));
        }
        const double count = num(sync, "completeSets");
        m.addHistogramSample(kFamily, "gmsl_sync_skew_us_bucket", kHelp, {{"device", device}, {"le", "+Inf"}}, count);
        m.addHistogramSample(kFamily, "gmsl_sync_skew_us_sum", kHelp, dev, num(sync, "meanSkewUs") * count);
        m.addHistogramSample(kFamily, "gmsl_sync_skew_us_count", kHelp, dev, count);
    }

    for (const auto& sensor : status.at("sensors")) {
        for (const auto& item : sensor.at("values").items()) {
            m.add("gmsl_sensor_value", kGauge, "Latest sensor reading",
                  {{"device", device}, {"sensor", sensor.value("id", "")}, {"type", sensor.value("type", "")},
                   {"field", item.key()}, {"unit", sensor.value("unit", "")}},
                  item.value().get<double>());
        }
    }

    if (const auto control = status.find("control"); control != status.end()) {
        m.add("gmsl_mqtt_connected", kGauge, "1 while connected to the broker", dev, control->value("mqttConnected", false) ? 1 : 0);
        m.add("gmsl_commands_received_total", kCounter, "Remote commands received", dev, num(*control, "commandsReceived"));
        m.add("gmsl_commands_rejected_total", kCounter, "Remote commands rejected", dev, num(*control, "commandsRejected"));
    }
    if (const auto storage = status.find("storage"); storage != status.end() && storage->value("retentionEnabled", false)) {
        m.add("gmsl_storage_retained_bytes", kGauge, "Encoded video kept on disk", dev, num(*storage, "retainedBytes"));
        m.add("gmsl_storage_deleted_segments_total", kCounter, "Segments removed by the storage limit", dev, num(*storage, "segmentsDeleted"));
    }
    return m.str();
}

}  // namespace gmsl
