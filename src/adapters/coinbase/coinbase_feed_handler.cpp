#include "hte/adapters/coinbase/coinbase_feed_handler.hpp"

#include <cstring>
#include <optional>

#include "hte/core/decimal.hpp"

#include <simdjson.h>

namespace hte::coinbase {

std::string_view to_string(FeedStatus status) noexcept {
    switch (status) {
        case FeedStatus::Ok:
            return "ok";
        case FeedStatus::Ignored:
            return "ignored";
        case FeedStatus::SequenceGap:
            return "sequence_gap";
        case FeedStatus::ProtocolError:
            return "protocol_error";
    }
    return "unknown";
}

namespace {

using simdjson::dom::array;
using simdjson::dom::element;

/// Thrown internally to abort processing of a malformed message.
struct MalformedMessage {
    std::string reason;
};

std::string_view get_string(const element& object, std::string_view key) {
    std::string_view value;
    if (object[key].get_string().get(value) != simdjson::SUCCESS) {
        throw MalformedMessage{"missing string field '" + std::string{key} + "'"};
    }
    return value;
}

array get_array(const element& object, std::string_view key) {
    array value;
    if (object[key].get_array().get(value) != simdjson::SUCCESS) {
        throw MalformedMessage{"missing array field '" + std::string{key} + "'"};
    }
    return value;
}

template <typename FixedPointT>
FixedPointT get_decimal(const element& object, std::string_view key) {
    const std::string_view text = get_string(object, key);
    const auto value = parse_fixed<FixedPointT>(text);
    if (!value) {
        throw MalformedMessage{"field '" + std::string{key} + "' = '" + std::string{text} +
                               "': " + std::string{to_string(value.error())}};
    }
    return *value;
}

Timestamp get_time(const element& object, std::string_view key) {
    const std::string_view text = get_string(object, key);
    const auto value = parse_rfc3339(text);
    if (!value) {
        throw MalformedMessage{"field '" + std::string{key} + "' is not RFC 3339: '" +
                               std::string{text} + "'"};
    }
    return *value;
}

}  // namespace

struct FeedHandler::Impl {
    Impl(const InstrumentRegistry& r, EventSink s) : registry{r}, sink{std::move(s)} {
        synchronized.resize(registry.size(), false);
    }

    const InstrumentRegistry& registry;
    EventSink sink;
    simdjson::dom::parser parser;
    std::vector<char> buffer;  // padded copy of the current message
    std::optional<std::uint64_t> last_sequence;
    std::vector<bool> synchronized;  // indexed by InstrumentId value
    FeedHandlerStats stats;
    std::string last_error;

    void reset_books(Timestamp time, std::uint64_t sequence) {
        for (std::size_t i = 0; i < synchronized.size(); ++i) {
            if (synchronized[i]) {
                synchronized[i] = false;
                sink(BookResetEvent{
                    .header = EventHeader{.instrument = InstrumentId{static_cast<std::uint32_t>(i)},
                                          .exchange_time = {},
                                          .receive_time = time,
                                          .venue_sequence = sequence}});
            }
        }
    }

    std::optional<InstrumentId> lookup(std::string_view product_id) {
        const auto id = registry.find(Venue::Coinbase, product_id);
        if (!id || id->value() >= synchronized.size()) {
            ++stats.unknown_products;
            return std::nullopt;
        }
        return id;
    }

    void handle_level2(const element& doc, Timestamp message_time, Timestamp receive_time,
                       std::uint64_t sequence) {
        for (const element event : get_array(doc, "events")) {
            const std::string_view type = get_string(event, "type");
            const std::string_view product_id = get_string(event, "product_id");
            const bool is_snapshot = type == "snapshot";
            if (!is_snapshot && type != "update") {
                throw MalformedMessage{"unknown l2 event type '" + std::string{type} + "'"};
            }
            const auto instrument = lookup(product_id);
            if (!instrument) {
                continue;
            }
            const std::size_t index = instrument->value();
            if (!is_snapshot && !synchronized[index]) {
                ++stats.updates_before_snapshot;
                continue;
            }
            const EventHeader base{.instrument = *instrument,
                                   .exchange_time = message_time,
                                   .receive_time = receive_time,
                                   .venue_sequence = sequence};
            if (is_snapshot) {
                ++stats.l2_snapshots;
                synchronized[index] = false;
                sink(BookResetEvent{.header = base});
            }
            const BookUpdateKind kind =
                is_snapshot ? BookUpdateKind::Snapshot : BookUpdateKind::Delta;
            for (const element update : get_array(event, "updates")) {
                const std::string_view side = get_string(update, "side");
                if (side != "bid" && side != "offer") {
                    throw MalformedMessage{"unknown l2 side '" + std::string{side} + "'"};
                }
                EventHeader header = base;
                header.exchange_time = get_time(update, "event_time");
                sink(BookLevelUpdate{.header = header,
                                     .price = get_decimal<Price>(update, "price_level"),
                                     .quantity = get_decimal<Quantity>(update, "new_quantity"),
                                     .side = side == "bid" ? Side::Buy : Side::Sell,
                                     .kind = kind});
                ++stats.l2_updates;
            }
            if (is_snapshot) {
                sink(BookSnapshotEndEvent{.header = base});
                synchronized[index] = true;
            }
        }
    }

    void handle_trades(const element& doc, Timestamp receive_time, std::uint64_t sequence) {
        for (const element event : get_array(doc, "events")) {
            const std::string_view type = get_string(event, "type");
            const array trades = get_array(event, "trades");
            if (type == "snapshot") {
                stats.snapshot_trades_skipped += trades.size();
                continue;
            }
            if (type != "update") {
                throw MalformedMessage{"unknown trades event type '" + std::string{type} + "'"};
            }
            for (const element trade : trades) {
                const auto instrument = lookup(get_string(trade, "product_id"));
                if (!instrument) {
                    continue;
                }
                const std::string_view maker_side = get_string(trade, "side");
                AggressorSide aggressor = AggressorSide::Unknown;
                if (maker_side == "BUY") {
                    aggressor = AggressorSide::Sell;  // maker bought, so the taker sold
                } else if (maker_side == "SELL") {
                    aggressor = AggressorSide::Buy;
                } else {
                    throw MalformedMessage{"unknown trade side '" + std::string{maker_side} + "'"};
                }
                sink(TradeEvent{.header = EventHeader{.instrument = *instrument,
                                                      .exchange_time = get_time(trade, "time"),
                                                      .receive_time = receive_time,
                                                      .venue_sequence = sequence},
                                .price = get_decimal<Price>(trade, "price"),
                                .quantity = get_decimal<Quantity>(trade, "size"),
                                .aggressor = aggressor});
                ++stats.trades;
            }
        }
    }

    FeedStatus fail(FeedStatus status, std::string reason, Timestamp time, std::uint64_t sequence) {
        last_error = std::move(reason);
        if (status == FeedStatus::SequenceGap) {
            ++stats.sequence_gaps;
        } else {
            ++stats.protocol_errors;
        }
        reset_books(time, sequence);
        last_sequence.reset();
        return status;
    }

    FeedStatus handle(std::string_view message, Timestamp receive_time) {
        ++stats.messages;
        buffer.resize(message.size() + simdjson::SIMDJSON_PADDING);
        std::memcpy(buffer.data(), message.data(), message.size());

        element doc;
        if (const auto error = parser.parse(buffer.data(), message.size(), false).get(doc);
            error != simdjson::SUCCESS) {
            return fail(FeedStatus::ProtocolError,
                        std::string{"invalid JSON: "} + simdjson::error_message(error),
                        receive_time, 0);
        }

        std::string_view channel;
        if (doc["channel"].get_string().get(channel) != simdjson::SUCCESS) {
            std::string_view type;
            if (doc["type"].get_string().get(type) == simdjson::SUCCESS && type == "error") {
                // Error format is not documented; keep the raw text for diagnosis.
                return fail(FeedStatus::ProtocolError, "venue error: " + std::string{message},
                            receive_time, 0);
            }
            ++stats.ignored;
            return FeedStatus::Ignored;
        }

        std::uint64_t sequence = 0;
        if (doc["sequence_num"].get_uint64().get(sequence) == simdjson::SUCCESS) {
            if (last_sequence && sequence != *last_sequence + 1) {
                return fail(FeedStatus::SequenceGap,
                            "sequence_num " + std::to_string(sequence) + " after " +
                                std::to_string(*last_sequence),
                            receive_time, sequence);
            }
            last_sequence = sequence;
        } else if (channel == "l2_data") {
            ++stats.unsequenced_l2;
        }

        try {
            if (channel == "heartbeats") {
                ++stats.heartbeats;
                return FeedStatus::Ok;
            }
            if (channel == "l2_data") {
                stats.last_l2_message_time = get_time(doc, "timestamp");
                handle_level2(doc, stats.last_l2_message_time, receive_time, sequence);
                return FeedStatus::Ok;
            }
            if (channel == "market_trades") {
                handle_trades(doc, receive_time, sequence);
                return FeedStatus::Ok;
            }
        } catch (const MalformedMessage& e) {
            return fail(FeedStatus::ProtocolError, std::string{channel} + ": " + e.reason,
                        receive_time, sequence);
        }
        ++stats.ignored;  // "subscriptions" acks and channels we do not consume
        return FeedStatus::Ignored;
    }
};

FeedHandler::FeedHandler(const InstrumentRegistry& registry, EventSink sink)
    : impl_{std::make_unique<Impl>(registry, std::move(sink))} {}

FeedHandler::~FeedHandler() = default;

FeedStatus FeedHandler::on_message(std::string_view message, Timestamp receive_time) {
    return impl_->handle(message, receive_time);
}

void FeedHandler::on_connection_reset(Timestamp time) {
    impl_->last_sequence.reset();
    impl_->reset_books(time, 0);
}

const FeedHandlerStats& FeedHandler::stats() const noexcept {
    return impl_->stats;
}

const std::string& FeedHandler::last_error() const noexcept {
    return impl_->last_error;
}

bool FeedHandler::is_synchronized(InstrumentId instrument) const noexcept {
    return instrument.value() < impl_->synchronized.size() &&
           impl_->synchronized[instrument.value()];
}

}  // namespace hte::coinbase
