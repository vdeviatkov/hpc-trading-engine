#include <gtest/gtest.h>

#include "hte/core/time.hpp"

namespace hte {
namespace {

std::int64_t ns(std::string_view text) {
    return to_unix_nanos(parse_rfc3339(text).value());
}

TEST(Rfc3339, ParsesUtcWithVariableFractionDigits) {
    EXPECT_EQ(ns("1970-01-01T00:00:00Z"), 0);
    EXPECT_EQ(ns("2023-02-09T20:32:50Z"), 1'675'974'770'000'000'000);
    EXPECT_EQ(ns("2023-02-09T20:32:50.714964855Z"), 1'675'974'770'714'964'855);
    EXPECT_EQ(ns("2023-02-09T20:32:50.71496485Z"), 1'675'974'770'714'964'850);  // 8 digits
    EXPECT_EQ(ns("2023-02-09T20:32:50.7Z"), 1'675'974'770'700'000'000);
    EXPECT_EQ(ns("2023-02-09t20:32:50z"), 1'675'974'770'000'000'000);  // lower case allowed
}

TEST(Rfc3339, AppliesOffsets) {
    EXPECT_EQ(ns("2023-02-09T21:32:50+01:00"), ns("2023-02-09T20:32:50Z"));
    EXPECT_EQ(ns("2023-02-09T15:02:50-05:30"), ns("2023-02-09T20:32:50Z"));
}

TEST(Rfc3339, CalendarEdges) {
    EXPECT_EQ(ns("2024-02-29T00:00:00Z"), 1'709'164'800'000'000'000);  // leap day
    EXPECT_EQ(parse_rfc3339("2023-02-29T00:00:00Z").error(), TimeParseError::InvalidDate);
    EXPECT_EQ(parse_rfc3339("2023-13-01T00:00:00Z").error(), TimeParseError::InvalidDate);
    EXPECT_EQ(parse_rfc3339("2023-01-01T24:00:00Z").error(), TimeParseError::InvalidDate);
    EXPECT_EQ(parse_rfc3339("2016-12-31T23:59:60Z").error(), TimeParseError::InvalidDate);
    EXPECT_LT(ns("1969-12-31T23:59:59.5Z"), 0);
}

TEST(Rfc3339, ExcessPrecision) {
    EXPECT_EQ(ns("2023-02-09T20:32:50.1234567890Z"), ns("2023-02-09T20:32:50.123456789Z"));
    EXPECT_EQ(parse_rfc3339("2023-02-09T20:32:50.1234567891Z").error(), TimeParseError::TooPrecise);
}

TEST(Rfc3339, RejectsMalformed) {
    for (const char* text :
         {"", "2023-02-09", "2023-02-09T20:32:50", "2023-02-09 20:32:50Z", "2023-02-09T20:32:50.Z",
          "2023-02-09T20:32:5Z", "2023-02-09T20:32:50+0100", "2023-02-09T20:32:50ZZ",
          "2023-02-09T20:32:50.12aZ", "x023-02-09T20:32:50Z",
          "2023-02-09 03:32:58.62071857 +0000 UTC"}) {
        SCOPED_TRACE(text);
        EXPECT_FALSE(parse_rfc3339(text).has_value());
    }
}

TEST(Rfc3339, FormatRoundTrip) {
    for (const char* text : {"2023-02-09T20:32:50.714964855Z", "1970-01-01T00:00:00.000000000Z",
                             "2024-02-29T23:59:59.999999999Z"}) {
        EXPECT_EQ(format_rfc3339(parse_rfc3339(text).value()), text);
    }
}

}  // namespace
}  // namespace hte
