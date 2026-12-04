#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>

#include "sensor/CsvSensorSource.hpp"

using namespace gmsl;
namespace fs = std::filesystem;

namespace {
class CsvSensorSourceTest : public ::testing::Test {
protected:
    fs::path dir = fs::temp_directory_path() / ("gmsl_csv_" + std::to_string(::testing::UnitTest::GetInstance()->random_seed()) +
                                                ::testing::UnitTest::GetInstance()->current_test_info()->name());
    void SetUp() override { fs::create_directories(dir); }
    void TearDown() override { fs::remove_all(dir); }

    fs::path file(const std::string& text) {
        const auto p = dir / "data.csv";
        std::ofstream(p) << text;
        return p;
    }
    /// The message of the exception the constructor throws for `text`.
    std::string error(const std::string& text, SensorKind kind = SensorKind::Temperature) {
        try {
            CsvSensorSource("t", kind, file(text), 1);
        } catch (const std::invalid_argument& e) {
            return e.what();
        }
        return "no error";
    }
};
constexpr TimestampNs kSec = 1'000'000'000;
}  // namespace

TEST_F(CsvSensorSourceTest, ScalarAndVectorFilesCarryUnitsAndFields) {
    CsvSensorSource temp("temp0", SensorKind::Temperature, file("time_s,value\n0,21.5\n1,21.6\n"), 1);
    EXPECT_EQ(temp.descriptor()->unit, "degC");
    EXPECT_EQ(temp.descriptor()->fields, (std::vector<std::string>{"value"}));
    EXPECT_EQ(temp.rows(), 2u);

    CsvSensorSource imu("imu0", SensorKind::Acceleration, file("time_s,x,y,z\n0,0.1,0.2,9.8\n"), 100);
    EXPECT_EQ(imu.descriptor()->unit, "m/s^2");
    EXPECT_DOUBLE_EQ(imu.descriptor()->rateHz, 100);
    EXPECT_EQ(imu.read(5).values, (std::vector<double>{0.1, 0.2, 9.8}));
}

TEST_F(CsvSensorSourceTest, PlaysBackAtRecordedSpeedWhateverThePollRate) {
    // Recording clock starts at 100 s: only differences matter.
    CsvSensorSource s("h", SensorKind::Humidity, file("time_s,value\n100,1\n101,2\n102,3\n"), 1, /*loop*/ false);
    const TimestampNs t0 = 50 * kSec;
    EXPECT_EQ(s.read(t0).values[0], 1) << "first read is aligned with the first row";
    EXPECT_EQ(s.read(t0 + kSec / 2).values[0], 1);
    EXPECT_EQ(s.read(t0 + kSec).values[0], 2);
    EXPECT_EQ(s.read(t0 + 2 * kSec + 1).values[0], 3);
    EXPECT_EQ(s.read(t0 + 10 * kSec).values[0], 3) << "without loop the last row repeats";
    EXPECT_EQ(s.read(t0 + kSec).timestampNs, t0 + kSec) << "samples carry the collector's clock";
}

TEST_F(CsvSensorSourceTest, LoopStartsAgainOneRowIntervalAfterTheLastRow) {
    CsvSensorSource s("h", SensorKind::Humidity, file("time_s,value\n0,1\n1,2\n2,3\n"), 1, /*loop*/ true);
    s.read(0);
    EXPECT_EQ(s.read(2 * kSec).values[0], 3);
    EXPECT_EQ(s.read(3 * kSec).values[0], 1) << "period = last row + median step = 3 s";
    EXPECT_EQ(s.read(4 * kSec).values[0], 2);
}

TEST_F(CsvSensorSourceTest, CommentsBlankLinesAndSpacesAreIgnored) {
    CsvSensorSource s("t", SensorKind::Temperature, file("# exported from logger\ntime_s, value\r\n\n0 , 20\n# gap\n1,21\n"), 1);
    EXPECT_EQ(s.rows(), 2u);
}

TEST_F(CsvSensorSourceTest, BadFilesFailAtStartupWithTheLine) {
    EXPECT_NE(error("time,value\n0,1\n").find("header must be 'time_s,value'"), std::string::npos);
    EXPECT_NE(error("time_s,value\n0,1\n", SensorKind::Acceleration).find("time_s,x,y,z"), std::string::npos)
        << "an acceleration file needs three axes";
    EXPECT_NE(error("time_s,value\n0,1\n1,abc\n").find("data.csv:3: 'abc' is not a number"), std::string::npos);
    EXPECT_NE(error("time_s,value\n0,1\n1,2,3\n").find(":3: expected 2 columns"), std::string::npos);
    EXPECT_NE(error("time_s,value\n0,1\n0,2\n").find(":3: time_s must increase"), std::string::npos);
    EXPECT_NE(error("time_s,value\n0,nan\n").find("is not a number"), std::string::npos);
    EXPECT_NE(error("time_s,value\n").find("no data rows"), std::string::npos);
    EXPECT_THROW(CsvSensorSource("t", SensorKind::Temperature, dir / "missing.csv", 1), std::invalid_argument);
    EXPECT_THROW(CsvSensorSource("t", SensorKind::Temperature, file("time_s,value\n0,1\n"), 0), std::invalid_argument);
}
