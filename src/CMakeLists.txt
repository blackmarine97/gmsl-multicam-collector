set(GMSL_WARNINGS -Wall -Wextra -Wpedantic -Wshadow -Wnon-virtual-dtor -Wold-style-cast)

# One static library per module. Dependencies point one way only:
#   core <- capture, sync, codec, storage, sensor, control <- net <- app
function(gmsl_module name)
    cmake_parse_arguments(M "" "" "SOURCES;DEPS" ${ARGN})
    add_library(${name} STATIC ${M_SOURCES})
    target_include_directories(${name} PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(${name} PUBLIC ${M_DEPS})
    target_compile_options(${name} PRIVATE ${GMSL_WARNINGS})
endfunction()

gmsl_module(gmsl_core
    SOURCES core/Clock.cpp core/CsvFile.cpp core/FrameBufferPool.cpp core/Histogram.cpp core/Logger.cpp core/PeriodicTask.cpp core/TimeFormat.cpp core/UrlRedaction.cpp
            ${GMSL_TSAN_SHIM}
    DEPS Threads::Threads)

gmsl_module(gmsl_capture
    SOURCES capture/ChannelSupervisor.cpp capture/DeviceCamera.cpp capture/FsyncTriggerGenerator.cpp
            capture/PixelFormat.cpp capture/SimulatedGmslCamera.cpp capture/V4l2Device.cpp
            capture/FfmpegVideoDevice.cpp capture/FileVideoSource.cpp capture/LiveVideoSources.cpp
            capture/TestPattern.cpp
    DEPS gmsl_core)

gmsl_module(gmsl_sync
    SOURCES sync/FrameSynchronizer.cpp sync/SyncStage.cpp sync/SyncMonitor.cpp sync/SyncCsvLogger.cpp
    DEPS gmsl_core)

gmsl_module(gmsl_codec
    SOURCES codec/X264Encoder.cpp
    DEPS gmsl_core gmsl_x264)

gmsl_module(gmsl_storage
    SOURCES storage/SegmentScheduler.cpp storage/SegmentTimeline.cpp storage/SegmentManifest.cpp storage/SegmentFileWriter.cpp storage/Mp4SegmentFileWriter.cpp storage/SegmentRetention.cpp
            storage/RunDirectory.cpp storage/RecentSegments.cpp storage/AsyncSegmentWriter.cpp
            storage/ChannelRecorder.cpp storage/RecordingDispatcher.cpp
    DEPS gmsl_core gmsl_sync)

gmsl_module(gmsl_sensor
    SOURCES sensor/SimulatedSensors.cpp sensor/CsvSensorSource.cpp sensor/SensorSampler.cpp sensor/SensorRecorder.cpp
    DEPS gmsl_core gmsl_storage)

gmsl_module(gmsl_control
    SOURCES control/ControlCommand.cpp control/FaultCommands.cpp control/RecordingCommands.cpp
    DEPS nlohmann_json::nlohmann_json)

gmsl_module(gmsl_net
    SOURCES net/TcpSocket.cpp net/TlsStream.cpp net/MqttCodec.cpp net/MqttClient.cpp net/MqttControlChannel.cpp
            net/HttpClient.cpp net/CurlHttpClient.cpp net/StatusReporter.cpp net/MetricsServer.cpp net/PrometheusFormat.cpp
    DEPS gmsl_core gmsl_control httplib::httplib nlohmann_json::nlohmann_json)

gmsl_module(gmsl_app
    SOURCES app/AppConfig.cpp app/Application.cpp app/CommandLine.cpp app/RecordingController.cpp
            app/StatusAggregator.cpp
    DEPS gmsl_capture gmsl_sync gmsl_codec gmsl_storage gmsl_sensor gmsl_control gmsl_net)

add_executable(gmsl_collector app/main.cpp)
target_link_libraries(gmsl_collector PRIVATE gmsl_app)
target_compile_options(gmsl_collector PRIVATE ${GMSL_WARNINGS})
install(TARGETS gmsl_collector RUNTIME DESTINATION bin)

if(TARGET gmsl_opencv)
    target_sources(gmsl_capture PRIVATE capture/OpenCvVideoDevice.cpp)
    target_compile_definitions(gmsl_capture PUBLIC GMSL_HAS_OPENCV)
    target_link_libraries(gmsl_capture PRIVATE gmsl_opencv)
endif()

if(CURL_FOUND)
    target_compile_definitions(gmsl_net PUBLIC GMSL_HAS_CURL)
    target_link_libraries(gmsl_net PUBLIC CURL::libcurl)
endif()

if(GMSL_ENABLE_TLS)
    target_compile_definitions(gmsl_net PUBLIC GMSL_HAS_TLS)
    target_link_libraries(gmsl_net PUBLIC OpenSSL::SSL OpenSSL::Crypto)
endif()
