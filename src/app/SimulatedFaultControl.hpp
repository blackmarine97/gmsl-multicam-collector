#pragma once

#include <cmath>
#include <vector>

#include "capture/ICameraSource.hpp"
#include "control/FaultCommands.hpp"

namespace gmsl {

/// Validates remote fault requests and forwards them to the simulated cameras.
class SimulatedFaultControl final : public IFaultControl {
public:
    explicit SimulatedFaultControl(std::vector<ILinkFaultInjector*> injectors) : injectors_(std::move(injectors)) {}

    std::string injectLinkFailure(int channel, double seconds) override {
        if (channel < 0 || channel >= static_cast<int>(injectors_.size())) return "channel out of range";
        if (!std::isfinite(seconds) || seconds <= 0.0 || seconds > 3600.0) return "seconds must be within (0, 3600]";
        injectors_[static_cast<std::size_t>(channel)]->injectLinkFailure(
            static_cast<TimestampNs>(seconds * static_cast<double>(kNsPerSec)));
        return {};
    }

private:
    std::vector<ILinkFaultInjector*> injectors_;
};

}  // namespace gmsl
