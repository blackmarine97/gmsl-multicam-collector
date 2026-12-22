include(GoogleTest)

add_library(gmsl_test_support STATIC
    support/H264Inspector.cpp
    support/FakeMqttBroker.cpp
    support/FakeRtspServer.cpp
    support/TestFrames.cpp)
target_include_directories(gmsl_test_support PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(gmsl_test_support PUBLIC gmsl_app GTest::gtest)

add_executable(gmsl_unit_tests
    unit/BoundedQueueTest.cpp
    unit/FrameBufferPoolTest.cpp
    unit/HistogramTest.cpp
    unit/PeriodicTaskTest.cpp
    unit/StageThreadTest.cpp
    unit/FrameSynchronizerTest.cpp
    unit/SyncStageTest.cpp
    unit/SyncMonitorTest.cpp
    unit/ChannelSupervisorTest.cpp
    unit/Mp4WriterTest.cpp
    unit/SegmentRetentionTest.cpp
    unit/RunDirectoryTest.cpp
    unit/RecentSegmentsTest.cpp
    unit/PrometheusFormatTest.cpp
    unit/DeviceCameraTest.cpp
    unit/VideoSourcesTest.cpp
    unit/AsyncSegmentWriterTest.cpp
    unit/DiskFullTest.cpp
    unit/CsvSensorSourceTest.cpp
    unit/SegmentSchedulerTest.cpp
    unit/SegmentTimelineTest.cpp
    unit/MqttCodecTest.cpp
    unit/ControlCommandTest.cpp
    unit/RecordingControllerTest.cpp
    unit/SensorTest.cpp
    unit/X264EncoderTest.cpp
    unit/ChannelRecorderTest.cpp
    unit/RecordingDispatcherTest.cpp
    unit/StatusReporterTest.cpp
    unit/AppConfigTest.cpp)
target_link_libraries(gmsl_unit_tests PRIVATE gmsl_test_support GTest::gtest_main)

add_executable(gmsl_integration_tests
    integration/PipelineIntegrationTest.cpp
    integration/SyncModeIntegrationTest.cpp
    integration/ChannelRecoveryIntegrationTest.cpp
    integration/MetricsAndBackendIntegrationTest.cpp
    integration/HttpStatusIntegrationTest.cpp
    integration/MqttControlIntegrationTest.cpp
    integration/FfmpegSourcesIntegrationTest.cpp)
target_link_libraries(gmsl_integration_tests PRIVATE gmsl_test_support GTest::gtest_main)

gtest_discover_tests(gmsl_unit_tests PROPERTIES LABELS unit DISCOVERY_TIMEOUT 30)
gtest_discover_tests(gmsl_integration_tests PROPERTIES LABELS integration TIMEOUT 120 DISCOVERY_TIMEOUT 30)
