#include "hte/core/time.hpp"

#include <format>

namespace hte {

namespace {

constexpr bool is_digit(char c) noexcept {
    return c >= '0' && c <= '9';
}

/// Parses exactly `count` digits at `pos`; returns -1 on failure.
constexpr int parse_digits(std::string_view text, std::size_t pos, std::size_t count) noexcept {
    if (pos + count > text.size()) {
        return -1;
    }
    int value = 0;
    for (std::size_t i = 0; i < count; ++i) {
        const char c = text[pos + i];
        if (!is_digit(c)) {
            return -1;
        }
        value = value * 10 + (c - '0');
    }
    return value;
}

}  // namespace

std::expected<Timestamp, TimeParseError> parse_rfc3339(std::string_view text) noexcept {
    // YYYY-MM-DDTHH:MM:SS  (19 chars) then optional fraction, then zone.
    if (text.size() < 20 || text[4] != '-' || text[7] != '-' ||
        (text[10] != 'T' && text[10] != 't') || text[13] != ':' || text[16] != ':') {
        return std::unexpected(TimeParseError::InvalidFormat);
    }
    const int year = parse_digits(text, 0, 4);
    const int month = parse_digits(text, 5, 2);
    const int day = parse_digits(text, 8, 2);
    const int hour = parse_digits(text, 11, 2);
    const int minute = parse_digits(text, 14, 2);
    const int second = parse_digits(text, 17, 2);
    if (year < 0 || month < 0 || day < 0 || hour < 0 || minute < 0 || second < 0) {
        return std::unexpected(TimeParseError::InvalidFormat);
    }
    if (hour > 23 || minute > 59 || second > 59) {
        return std::unexpected(TimeParseError::InvalidDate);
    }
    const std::chrono::year_month_day ymd{std::chrono::year{year},
                                          std::chrono::month{static_cast<unsigned>(month)},
                                          std::chrono::day{static_cast<unsigned>(day)}};
    if (!ymd.ok()) {
        return std::unexpected(TimeParseError::InvalidDate);
    }

    std::size_t pos = 19;
    std::int64_t nanos = 0;
    if (pos < text.size() && text[pos] == '.') {
        ++pos;
        const std::size_t begin = pos;
        int digits = 0;
        while (pos < text.size() && is_digit(text[pos])) {
            if (digits < 9) {
                nanos = nanos * 10 + (text[pos] - '0');
            } else if (text[pos] != '0') {
                return std::unexpected(TimeParseError::TooPrecise);
            }
            ++digits;
            ++pos;
        }
        if (pos == begin) {
            return std::unexpected(TimeParseError::InvalidFormat);
        }
        for (int i = digits; i < 9; ++i) {
            nanos *= 10;
        }
    }

    if (pos >= text.size()) {
        return std::unexpected(TimeParseError::InvalidFormat);
    }
    std::int64_t offset_seconds = 0;
    const char zone = text[pos];
    if (zone == 'Z' || zone == 'z') {
        ++pos;
    } else if (zone == '+' || zone == '-') {
        const int oh = parse_digits(text, pos + 1, 2);
        const int om = parse_digits(text, pos + 4, 2);
        if (oh < 0 || om < 0 || pos + 3 >= text.size() || text[pos + 3] != ':') {
            return std::unexpected(TimeParseError::InvalidFormat);
        }
        if (oh > 23 || om > 59) {
            return std::unexpected(TimeParseError::InvalidDate);
        }
        offset_seconds = (zone == '+' ? 1 : -1) * (oh * 3600 + om * 60);
        pos += 6;
    } else {
        return std::unexpected(TimeParseError::InvalidFormat);
    }
    if (pos != text.size()) {
        return std::unexpected(TimeParseError::InvalidFormat);
    }

    const auto days = std::chrono::sys_days{ymd}.time_since_epoch().count();
    const std::int64_t seconds = static_cast<std::int64_t>(days) * 86'400 + hour * 3600 +
                                 minute * 60 + second - offset_seconds;
    return timestamp_from_unix_nanos(seconds * 1'000'000'000 + nanos);
}

std::string format_rfc3339(Timestamp timestamp) {
    const auto days = std::chrono::floor<std::chrono::days>(timestamp);
    const std::chrono::year_month_day ymd{days};
    const std::chrono::hh_mm_ss time{timestamp - days};
    return std::format("{:04}-{:02}-{:02}T{:02}:{:02}:{:02}.{:09}Z", static_cast<int>(ymd.year()),
                       static_cast<unsigned>(ymd.month()), static_cast<unsigned>(ymd.day()),
                       time.hours().count(), time.minutes().count(), time.seconds().count(),
                       time.subseconds().count());
}

}  // namespace hte
