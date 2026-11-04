#pragma once

#include <string>

#include "control/ControlCommand.hpp"

namespace gmsl {

/// Deliberately separate from IRecordingControl: fault injection exists only on
/// simulated hardware, and production backends simply do not register it.
class IFaultControl {
public:
    virtual ~IFaultControl() = default;
    /// Returns an empty string on success, else the reason for rejection.
    virtual std::string injectLinkFailure(int channel, double seconds) = 0;
};

/// Registers: inject_link_failure{channel, seconds}
void registerFaultCommands(CommandDispatcher& dispatcher, IFaultControl& control);

}  // namespace gmsl
