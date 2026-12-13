#pragma once

#include <deque>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "hte/adapters/coinbase/coinbase_feed_handler.hpp"
#include "hte/data/event_log.hpp"
#include "hte/events/event_loop.hpp"
#include "hte/market/instrument_registry.hpp"

namespace hte::coinbase {

/// Replays Coinbase recordings from the *raw* venue messages: each file's
/// raw records are re-normalized with a fresh FeedHandler, resetting it at
/// the recorded Connected/Disconnected annotations exactly as the recorder
/// did. By the Phase 4 determinism contract this yields the same events as
/// the recorded normalized stream; comparing both is a replay cross-check.
///
/// Instrument ids must be identical in every file (the recorder writes the
/// same registry to each file); a mismatch stops the source with an error.
class RawLogEventSource final : public EventSource {
public:
    explicit RawLogEventSource(std::vector<std::filesystem::path> files);
    ~RawLogEventSource() override;

    std::optional<TimedEvent> next() override;

    [[nodiscard]] const std::optional<std::string>& error() const noexcept { return error_; }
    [[nodiscard]] bool incomplete() const noexcept override {
        return error_.has_value() || truncated_;
    }
    [[nodiscard]] const FeedHandlerStats* feed_stats() const noexcept;

private:
    bool open_next_file();
    bool pump();  // reads records until events are queued; false at end/error

    std::vector<std::filesystem::path> files_;
    std::size_t next_file_ = 0;
    std::optional<EventLogReader> reader_;
    InstrumentRegistry registry_;
    std::unique_ptr<FeedHandler> handler_;
    std::deque<TimedEvent> pending_;
    std::optional<std::string> error_;
    bool truncated_{};
};

}  // namespace hte::coinbase
