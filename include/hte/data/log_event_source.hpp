#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "hte/data/event_log.hpp"
#include "hte/events/event_loop.hpp"
#include "hte/market/instrument.hpp"

namespace hte {

/// Replays the *normalized* events (RecordType::NormalizedEvent) of one or
/// more event log files, in file order and record order, timestamped with
/// each record's receive time.
///
/// Integrity: a truncated tail ends that file (the expected result of a
/// crash) and replay continues with the next file; corruption or an
/// undecodable record stops the source (fail closed) and sets error().
class LogEventSource final : public EventSource {
public:
    explicit LogEventSource(std::vector<std::filesystem::path> files);

    std::optional<TimedEvent> next() override;

    [[nodiscard]] bool incomplete() const noexcept override {
        return error_.has_value() || truncated_files_ != 0;
    }

    /// Set when replay stopped because a file could not be trusted.
    [[nodiscard]] const std::optional<std::string>& error() const noexcept { return error_; }
    /// Instrument definitions seen so far (deduplicated by id).
    [[nodiscard]] const std::vector<Instrument>& instruments() const noexcept {
        return instruments_;
    }
    [[nodiscard]] std::size_t truncated_files() const noexcept { return truncated_files_; }

    /// Reads only the instrument records of `files` (to set up books
    /// before replay starts).
    [[nodiscard]] static std::vector<Instrument> read_instruments(
        const std::vector<std::filesystem::path>& files);

private:
    bool open_next_file();
    void remember(const Instrument& instrument);

    std::vector<std::filesystem::path> files_;
    std::size_t next_file_ = 0;
    std::optional<EventLogReader> reader_;
    std::vector<Instrument> instruments_;
    std::optional<std::string> error_;
    std::size_t truncated_files_ = 0;
};

/// Expands directories into their `*.hlog` files (sorted by name, which is
/// chronological for recorder output) and keeps explicit files as given.
[[nodiscard]] std::vector<std::filesystem::path> expand_log_paths(
    const std::vector<std::filesystem::path>& paths);

}  // namespace hte
