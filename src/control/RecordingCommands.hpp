#pragma once

#include "control/ControlCommand.hpp"
#include "control/IRecordingControl.hpp"

namespace gmsl {

/// Registers the standard command set:
///   start_recording, stop_recording, set_fps{fps}, set_segment_duration{seconds},
///   set_bitrate{kbps}, force_keyframe, report_status, ping, help
void registerRecordingCommands(CommandDispatcher& dispatcher, IRecordingControl& control);

}  // namespace gmsl
