#include "app/CommandLine.hpp"

#include <functional>
#include <map>
#include <stdexcept>

namespace gmsl {

std::string usage() {
    return R"(Usage: gmsl_collector [options]

  --config <file>        JSON config (see config/default.json)
  --duration <sec>       stop after N seconds (0 = until Ctrl+C)
  --output <dir>         output directory
  --device-id <id>       device id used in MQTT topics and status URL
  --channels <n>         number of camera channels (1..8)
  --resolution <WxH>     e.g. 1920x1080
  --fps <fps>            capture frame rate
  --sync-mode <mode>     fsync | freerun
  --segment <sec>        file split interval
  --bitrate <kbps>       H.264 bitrate per channel
  --container <fmt>      h264 (raw, survives a crash) | mp4 (plays anywhere)
  --status-url <url>     status server base URL (e.g. http://localhost:8080)
  --no-status            disable HTTP status reporting
  --mqtt-host <host>     MQTT broker host
  --mqtt-port <port>     MQTT broker port
  --no-mqtt              disable MQTT control
  --no-sensors           disable sensor sampling
  --log-level <lvl>      debug | info | warn | error
  --print-config         print the effective config and exit
  -h, --help             this text
)";
}

namespace {
/// std::stod alone accepts "25abc" as 25.
double parseDouble(const std::string& option, const std::string& text) {
    try {
        std::size_t used = 0;
        const double value = std::stod(text, &used);
        if (used == text.size()) return value;
    } catch (const std::exception&) {
        // Reported below with the option name.
    }
    throw std::invalid_argument(option + " expects a number, got '" + text + "'");
}

int parseInt(const std::string& option, const std::string& text) {
    try {
        std::size_t used = 0;
        const int value = std::stoi(text, &used);
        if (used == text.size()) return value;
    } catch (const std::exception&) {
        // Reported below with the option name.
    }
    throw std::invalid_argument(option + " expects an integer, got '" + text + "'");
}
}  // namespace

CommandLineResult parseCommandLine(const std::vector<std::string>& args) {
    CommandLineResult result;
    try {
        AppConfig cfg;
        // Pass 1: config file, so explicit flags always win regardless of order.
        for (std::size_t i = 0; i < args.size(); ++i)
            if (args[i] == "--config" && i + 1 < args.size()) cfg = AppConfig::loadFile(args[i + 1]);

        using Setter = std::function<void(const std::string&)>;
        const std::map<std::string, Setter> withValue = {
            {"--config", [](const std::string&) {}},
            {"--duration", [&](const std::string& s) { cfg.durationSec = parseDouble("--duration", s); }},
            {"--output", [&](const std::string& s) { cfg.outputDir = s; }},
            {"--device-id", [&](const std::string& s) { cfg.deviceId = s; }},
            {"--channels", [&](const std::string& s) { cfg.video.channels = parseInt("--channels", s); }},
            {"--resolution",
             [&](const std::string& s) {
                 const auto x = s.find('x');
                 if (x == std::string::npos) throw std::invalid_argument("--resolution expects WxH");
                 cfg.video.width = parseInt("--resolution", s.substr(0, x));
                 cfg.video.height = parseInt("--resolution", s.substr(x + 1));
             }},
            {"--fps", [&](const std::string& s) { cfg.video.fps = parseDouble("--fps", s); }},
            {"--sync-mode", [&](const std::string& s) { cfg.video.syncMode = parseSyncMode(s); }},
            {"--segment", [&](const std::string& s) { cfg.video.segmentSeconds = parseDouble("--segment", s); }},
            {"--bitrate", [&](const std::string& s) { cfg.video.bitrateKbps = parseInt("--bitrate", s); }},
            {"--container", [&](const std::string& s) { cfg.video.container = s; }},
            {"--status-url", [&](const std::string& s) { cfg.status.baseUrl = s; }},
            {"--mqtt-host", [&](const std::string& s) { cfg.mqtt.host = s; }},
            {"--mqtt-port", [&](const std::string& s) { cfg.mqtt.port = parseInt("--mqtt-port", s); }},
            {"--log-level", [&](const std::string& s) { cfg.logLevel = s; }},
        };
        const std::map<std::string, std::function<void()>> flags = {
            {"--no-status", [&] { cfg.status.enabled = false; }},
            {"--no-mqtt", [&] { cfg.mqtt.enabled = false; }},
            {"--no-sensors", [&] { cfg.sensors.enabled = false; }},
            {"--print-config", [&] { result.printConfig = true; }},
        };

        for (std::size_t i = 0; i < args.size(); ++i) {
            const std::string& a = args[i];
            if (a == "-h" || a == "--help") {
                result.message = usage();
                return result;
            }
            if (auto f = flags.find(a); f != flags.end()) {
                f->second();
                continue;
            }
            auto w = withValue.find(a);
            if (w == withValue.end()) throw std::invalid_argument("unknown option " + a);
            if (i + 1 >= args.size()) throw std::invalid_argument(a + " requires a value");
            w->second(args[++i]);
        }
        cfg.validate();
        result.config = cfg;
    } catch (const std::exception& e) {
        result.exitCode = 2;
        result.message = std::string("error: ") + e.what() + "\n\n" + usage();
    }
    return result;
}

}  // namespace gmsl
