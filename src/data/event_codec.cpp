#include "hte/data/event_codec.hpp"

#include <type_traits>

namespace hte {

namespace {

// Stable on-disk tags. Never renumber; append only.
enum class EventTag : std::uint8_t {
    Trade = 1,
    Quote = 2,
    BookLevel = 3,
    BookReset = 4,
    BookSnapshotEnd = 5,
    Bar = 6,
    InstrumentStatus = 7,
};

void put_header(ByteWriter& w, const EventHeader& h) {
    w.put<std::uint32_t>(h.instrument.value());
    w.put<std::int64_t>(to_unix_nanos(h.exchange_time));
    w.put<std::int64_t>(to_unix_nanos(h.receive_time));
    w.put<std::uint64_t>(h.venue_sequence);
}

EventHeader get_header(ByteReader& r) {
    EventHeader h{};
    h.instrument = InstrumentId{r.get<std::uint32_t>()};
    h.exchange_time = timestamp_from_unix_nanos(r.get<std::int64_t>());
    h.receive_time = timestamp_from_unix_nanos(r.get<std::int64_t>());
    h.venue_sequence = r.get<std::uint64_t>();
    return h;
}

void put_price(ByteWriter& w, Price p) {
    w.put<std::int64_t>(p.raw());
}
void put_qty(ByteWriter& w, Quantity q) {
    w.put<std::int64_t>(q.raw());
}
Price get_price(ByteReader& r) {
    return Price::from_raw(r.get<std::int64_t>());
}
Quantity get_qty(ByteReader& r) {
    return Quantity::from_raw(r.get<std::int64_t>());
}

template <typename Enum>
bool enum_in_range(std::uint8_t raw, Enum last) noexcept {
    return raw <= static_cast<std::uint8_t>(last);
}

}  // namespace

std::string_view to_string(CodecError error) noexcept {
    switch (error) {
        case CodecError::Truncated:
            return "truncated payload";
        case CodecError::UnknownType:
            return "unknown type tag";
        case CodecError::InvalidValue:
            return "invalid field value";
        case CodecError::TrailingBytes:
            return "trailing bytes";
    }
    return "unknown";
}

void ByteWriter::put_string(std::string_view text) {
    put<std::uint16_t>(static_cast<std::uint16_t>(text.size()));
    const std::size_t offset = out_.size();
    out_.resize(offset + text.size());
    std::memcpy(out_.data() + offset, text.data(), text.size());
}

std::string ByteReader::get_string() {
    const auto length = get<std::uint16_t>();
    if (!ok_ || pos_ + length > data_.size()) {
        ok_ = false;
        pos_ = data_.size();
        return {};
    }
    std::string text(reinterpret_cast<const char*>(data_.data() + pos_), length);
    pos_ += length;
    return text;
}

void encode_market_event(const MarketEvent& event, std::vector<std::byte>& out) {
    ByteWriter w{out};
    std::visit(
        [&w](const auto& e) {
            using T = std::decay_t<decltype(e)>;
            if constexpr (std::is_same_v<T, TradeEvent>) {
                w.put<std::uint8_t>(static_cast<std::uint8_t>(EventTag::Trade));
                put_header(w, e.header);
                put_price(w, e.price);
                put_qty(w, e.quantity);
                w.put<std::uint8_t>(static_cast<std::uint8_t>(e.aggressor));
            } else if constexpr (std::is_same_v<T, QuoteEvent>) {
                w.put<std::uint8_t>(static_cast<std::uint8_t>(EventTag::Quote));
                put_header(w, e.header);
                put_price(w, e.bid_price);
                put_qty(w, e.bid_quantity);
                put_price(w, e.ask_price);
                put_qty(w, e.ask_quantity);
            } else if constexpr (std::is_same_v<T, BookLevelUpdate>) {
                w.put<std::uint8_t>(static_cast<std::uint8_t>(EventTag::BookLevel));
                put_header(w, e.header);
                put_price(w, e.price);
                put_qty(w, e.quantity);
                w.put<std::uint8_t>(static_cast<std::uint8_t>(e.side));
                w.put<std::uint8_t>(static_cast<std::uint8_t>(e.kind));
            } else if constexpr (std::is_same_v<T, BookResetEvent>) {
                w.put<std::uint8_t>(static_cast<std::uint8_t>(EventTag::BookReset));
                put_header(w, e.header);
            } else if constexpr (std::is_same_v<T, BookSnapshotEndEvent>) {
                w.put<std::uint8_t>(static_cast<std::uint8_t>(EventTag::BookSnapshotEnd));
                put_header(w, e.header);
            } else if constexpr (std::is_same_v<T, BarEvent>) {
                w.put<std::uint8_t>(static_cast<std::uint8_t>(EventTag::Bar));
                put_header(w, e.header);
                w.put<std::int64_t>(e.interval.count());
                put_price(w, e.open);
                put_price(w, e.high);
                put_price(w, e.low);
                put_price(w, e.close);
                put_qty(w, e.volume);
            } else {
                static_assert(std::is_same_v<T, InstrumentStatusEvent>);
                w.put<std::uint8_t>(static_cast<std::uint8_t>(EventTag::InstrumentStatus));
                put_header(w, e.header);
                w.put<std::uint8_t>(static_cast<std::uint8_t>(e.status));
            }
        },
        event);
}

std::expected<MarketEvent, CodecError> decode_market_event(std::span<const std::byte> payload) {
    ByteReader r{payload};
    const auto tag = r.get<std::uint8_t>();
    if (!r.ok()) {
        return std::unexpected(CodecError::Truncated);
    }
    MarketEvent event;
    switch (static_cast<EventTag>(tag)) {
        case EventTag::Trade: {
            TradeEvent e{.header = get_header(r), .price = get_price(r), .quantity = get_qty(r)};
            const auto aggressor = r.get<std::uint8_t>();
            if (r.ok() && !enum_in_range(aggressor, AggressorSide::Sell)) {
                return std::unexpected(CodecError::InvalidValue);
            }
            e.aggressor = static_cast<AggressorSide>(aggressor);
            event = e;
            break;
        }
        case EventTag::Quote: {
            QuoteEvent e{};
            e.header = get_header(r);
            e.bid_price = get_price(r);
            e.bid_quantity = get_qty(r);
            e.ask_price = get_price(r);
            e.ask_quantity = get_qty(r);
            event = e;
            break;
        }
        case EventTag::BookLevel: {
            BookLevelUpdate e{};
            e.header = get_header(r);
            e.price = get_price(r);
            e.quantity = get_qty(r);
            const auto side = r.get<std::uint8_t>();
            const auto kind = r.get<std::uint8_t>();
            if (r.ok() &&
                (!enum_in_range(side, Side::Sell) || !enum_in_range(kind, BookUpdateKind::Delta))) {
                return std::unexpected(CodecError::InvalidValue);
            }
            e.side = static_cast<Side>(side);
            e.kind = static_cast<BookUpdateKind>(kind);
            event = e;
            break;
        }
        case EventTag::BookReset:
            event = BookResetEvent{.header = get_header(r)};
            break;
        case EventTag::BookSnapshotEnd:
            event = BookSnapshotEndEvent{.header = get_header(r)};
            break;
        case EventTag::Bar: {
            BarEvent e{};
            e.header = get_header(r);
            e.interval = Duration{r.get<std::int64_t>()};
            e.open = get_price(r);
            e.high = get_price(r);
            e.low = get_price(r);
            e.close = get_price(r);
            e.volume = get_qty(r);
            event = e;
            break;
        }
        case EventTag::InstrumentStatus: {
            InstrumentStatusEvent e{};
            e.header = get_header(r);
            const auto status = r.get<std::uint8_t>();
            if (r.ok() && !enum_in_range(status, TradingStatus::Closed)) {
                return std::unexpected(CodecError::InvalidValue);
            }
            e.status = static_cast<TradingStatus>(status);
            event = e;
            break;
        }
        default:
            return std::unexpected(CodecError::UnknownType);
    }
    if (!r.ok()) {
        return std::unexpected(CodecError::Truncated);
    }
    if (!r.at_end()) {
        return std::unexpected(CodecError::TrailingBytes);
    }
    return event;
}

void encode_instrument(const Instrument& instrument, std::vector<std::byte>& out) {
    ByteWriter w{out};
    const InstrumentSpec& s = instrument.spec;
    w.put<std::uint32_t>(instrument.id.value());
    w.put_string(s.symbol);
    w.put<std::uint8_t>(static_cast<std::uint8_t>(s.venue));
    w.put<std::uint8_t>(static_cast<std::uint8_t>(s.asset_class));
    w.put_string(s.base_asset);
    w.put_string(s.quote_asset);
    put_price(w, s.tick_size);
    put_qty(w, s.lot_size);
    put_qty(w, s.min_quantity);
    w.put<std::int64_t>(s.min_notional.raw());
    w.put<std::uint8_t>(static_cast<std::uint8_t>(s.session));
}

std::expected<Instrument, CodecError> decode_instrument(std::span<const std::byte> payload) {
    ByteReader r{payload};
    Instrument instrument{};
    instrument.id = InstrumentId{r.get<std::uint32_t>()};
    InstrumentSpec& s = instrument.spec;
    s.symbol = r.get_string();
    const auto venue = r.get<std::uint8_t>();
    const auto asset_class = r.get<std::uint8_t>();
    s.base_asset = r.get_string();
    s.quote_asset = r.get_string();
    s.tick_size = get_price(r);
    s.lot_size = get_qty(r);
    s.min_quantity = get_qty(r);
    s.min_notional = Amount::from_raw(r.get<std::int64_t>());
    const auto session = r.get<std::uint8_t>();
    if (!r.ok()) {
        return std::unexpected(CodecError::Truncated);
    }
    if (!r.at_end()) {
        return std::unexpected(CodecError::TrailingBytes);
    }
    if (venue >= kVenueCount || !enum_in_range(asset_class, AssetClass::CryptoSpot) ||
        !enum_in_range(session, SessionType::ExchangeSessions)) {
        return std::unexpected(CodecError::InvalidValue);
    }
    s.venue = static_cast<Venue>(venue);
    s.asset_class = static_cast<AssetClass>(asset_class);
    s.session = static_cast<SessionType>(session);
    return instrument;
}

}  // namespace hte
