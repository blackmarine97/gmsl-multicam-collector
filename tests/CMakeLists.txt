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
    unit/LoggerTest.cpp
    unit/PeriodicTaskTest.cpp
    unit/StageThreadTest.cpp
    unit/FrameSynchronizerTest.cpp
    unit/SyncStageTest.cpp
    unit/SyncMonitorTest.cpp
    unit/SyncCsvLoggerTest.cpp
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
    integration/FfmpegSourcesIntegrationTest.cpp
    integration/OpenCvDeviceIntegrationTest.cpp)
target_link_libraries(gmsl_integration_tests PRIVATE gmsl_test_support GTest::gtest_main)

# Tests write under the temp directory with fixed names. One per build tree lets several trees
# (Release, ASan, TSan) be tested at the same time.
set(GMSL_TEST_TMPDIR ${CMAKE_BINARY_DIR}/test-tmp)
file(MAKE_DIRECTORY ${GMSL_TEST_TMPDIR})

gtest_discover_tests(gmsl_unit_tests PROPERTIES LABELS unit ENVIRONMENT "TMPDIR=${GMSL_TEST_TMPDIR}" DISCOVERY_TIMEOUT 30)
gtest_discover_tests(gmsl_integration_tests PROPERTIES LABELS integration ENVIRONMENT "TMPDIR=${GMSL_TEST_TMPDIR}" TIMEOUT 120 DISCOVERY_TIMEOUT 30)
