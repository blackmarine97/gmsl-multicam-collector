#include "control/FaultCommands.hpp"

#include <cstdint>
#include <limits>

namespace gmsl {
namespace {

class InjectLinkFailure final : public ICommandHandler {
public:
    explicit InjectLinkFailure(IFaultControl& control) : control_(control) {}

    CommandResult execute(const nlohmann::json& params) override {
        const auto channel = params.find("channel");
        const auto seconds = params.find("seconds");
        if (channel == params.end() || !channel->is_number_integer())
            return CommandResult::failure("missing integer param 'channel'");
        if (seconds == params.end() || !seconds->is_number())
            return CommandResult::failure("missing numeric param 'seconds'");
        // Read wide, then range-check: get<int>() would wrap 4294967296 to channel 0.
        // (Unsigned values past INT64_MAX come out negative and are rejected too.)
        const auto ch = channel->get<std::int64_t>();
        if (ch < 0 || ch > std::numeric_limits<int>::max()) return CommandResult::failure("channel " + channel->dump() + " out of range");
        if (auto error = control_.injectLinkFailure(static_cast<int>(ch), seconds->get<double>()); !error.empty())
            return CommandResult::failure(error);
        return CommandResult::success("link failure injected", params);
    }
    std::string description() const override { return "simulate a GMSL link drop on one channel"; }

private:
    IFaultControl& control_;
};

}  // namespace

void registerFaultCommands(CommandDispatcher& dispatcher, IFaultControl& control) {
    dispatcher.registerHandler("inject_link_failure", std::make_unique<InjectLinkFailure>(control));
}

}  // namespace gmsl
