#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "hte/core/time.hpp"
#include "hte/events/market_events.hpp"
#include "hte/market/instrument_registry.hpp"

namespace hte::coinbase {

/// Result of handling one venue message.
enum class FeedStatus : std::uint8_t {
    Ok,             ///< Processed; zero or more events emitted.
    Ignored,        ///< Valid but not relevant (acks, unknown channels).
    SequenceGap,    ///< sequence_num not consecutive: books reset, reconnect.
    ProtocolError,  ///< Malformed or error message: books reset, reconnect.
};

[[nodiscard]] std::string_view to_string(FeedStatus status) noexcept;

struct FeedHandlerStats {
    std::uint64_t messages = 0;
    std::uint64_t heartbeats = 0;
    Timestamp last_l2_message_time{};
    std::uint64_t unsequenced_l2{};
    std::uint64_t l2_snapshots = 0;
    std::uint64_t l2_updates = 0;  ///< Individual level updates (snapshot + delta).
    std::uint64_t trades = 0;
    std::uint64_t snapshot_trades_skipped = 0;
    std::uint64_t ignored = 0;
    std::uint64_t unknown_products = 0;
    std::uint64_t updates_before_snapshot = 0;
    std::uint64_t sequence_gaps = 0;
    std::uint64_t protocol_errors = 0;
};

/// Translates Coinbase Advanced Trade public WebSocket messages (heartbeats,
/// level2, market_trades) into normalized MarketEvents.
///
/// Book synchronization:
/// - A level2 "snapshot" event emits BookResetEvent, one Snapshot
///   BookLevelUpdate per level, then BookSnapshotEndEvent.
/// - "update" events emit Delta BookLevelUpdates (new_quantity is absolute;
///   "0" removes the level). Updates for a product before its snapshot are
///   dropped and counted.
///
/// Fail closed: `sequence_num` must increase by exactly 1 per message on a
/// connection. A gap, a reordering, a malformed message or a venue error
/// emits BookResetEvent for every synchronized product (their books are no
/// longer trustworthy) and returns SequenceGap/ProtocolError; the caller must
/// reconnect, call on_connection_reset(), and resubscribe to get new
/// snapshots.
///
/// Trades: only "update" trades are emitted. The documented `side` is the
/// maker's side, so the aggressor is the opposite side. "snapshot" trades
/// (recent history sent on subscribe) are skipped to avoid duplicates
/// across reconnects; they remain available in the raw recording.
///
/// Thread-safety: none. Allocation: messages are copied into an internal
/// padded buffer that grows to the largest message seen; steady-state
/// handling does not allocate except inside the event sink.
class FeedHandler {
public:
    using EventSink = std::function<void(const MarketEvent&)>;

    /// `registry` must outlive the handler; products are looked up by
    /// (Venue::Coinbase, product_id).
    FeedHandler(const InstrumentRegistry& registry, EventSink sink);
    ~FeedHandler();
    FeedHandler(const FeedHandler&) = delete;
    FeedHandler& operator=(const FeedHandler&) = delete;

    FeedStatus on_message(std::string_view message, Timestamp receive_time);

    /// Call when a connection is (re)established or lost: forgets the
    /// sequence baseline and emits BookResetEvent for synchronized books.
    void on_connection_reset(Timestamp time);

    [[nodiscard]] const FeedHandlerStats& stats() const noexcept;
    /// Description of the last SequenceGap / ProtocolError.
    [[nodiscard]] const std::string& last_error() const noexcept;
    /// True if the product's book has received a snapshot on this connection.
    [[nodiscard]] bool is_synchronized(InstrumentId instrument) const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace hte::coinbase
