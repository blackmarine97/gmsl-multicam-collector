#include "control/FaultCommands.hpp"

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
        if (auto error = control_.injectLinkFailure(channel->get<int>(), seconds->get<double>()); !error.empty())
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
