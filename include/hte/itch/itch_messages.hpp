#pragma once

// Nasdaq TotalView-ITCH 5.0 message decoding.
//
// Source of truth: "Nasdaq TotalView-ITCH 5.0" specification,
// https://nasdaqtrader.com/content/technicalsupport/specifications/dataproducts/NQTVITCHspecification.pdf
// (consulted 2026-12-12). Field names, offsets and lengths below follow the
// specification's message format tables. All integers are big-endian and
// unsigned; alpha fields are ASCII, left-justified, space-padded; Price(4)
// has 4 implied decimals, Price(8) has 8; timestamps are nanoseconds since
// midnight (6 bytes).
//
// Decoding is zero-copy and allocation-free: decode() reads fields directly
// from the payload into small value structs and dispatches on the message
// type to a handler.

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>

namespace hte::itch {

// -- Field primitives ----------------------------------------------------------

[[nodiscard]] inline std::uint16_t read_u16(const std::byte* p) noexcept {
    return static_cast<std::uint16_t>((static_cast<unsigned>(p[0]) << 8) |
                                      static_cast<unsigned>(p[1]));
}
[[nodiscard]] inline std::uint32_t read_u32(const std::byte* p) noexcept {
    std::uint32_t v;
    std::memcpy(&v, p, 4);
    return __builtin_bswap32(v);
}
[[nodiscard]] inline std::uint64_t read_u64(const std::byte* p) noexcept {
    std::uint64_t v;
    std::memcpy(&v, p, 8);
    return __builtin_bswap64(v);
}
/// 6-byte big-endian timestamp (nanoseconds since midnight).
[[nodiscard]] inline std::uint64_t read_u48(const std::byte* p) noexcept {
    return (static_cast<std::uint64_t>(read_u16(p)) << 32) | read_u32(p + 2);
}
[[nodiscard]] inline char read_char(const std::byte* p) noexcept {
    return static_cast<char>(p[0]);
}

template <std::size_t N>
[[nodiscard]] inline std::array<char, N> read_alpha(const std::byte* p) noexcept {
    std::array<char, N> out;
    std::memcpy(out.data(), p, N);
    return out;
}

/// Alpha field without the right space padding.
template <std::size_t N>
[[nodiscard]] std::string_view trimmed(const std::array<char, N>& alpha) noexcept {
    std::size_t length = N;
    while (length > 0 && alpha[length - 1] == ' ') {
        --length;
    }
    return {alpha.data(), length};
}

using Stock = std::array<char, 8>;
using Mpid = std::array<char, 4>;

/// Price(4) scale: 10^4. Max documented value 200,000.0000.
inline constexpr std::uint32_t kPrice4Scale = 10'000;

// -- Messages (field order as in the specification) ------------------------------

/// Fields common to every message: type (offset 0), stock locate (1),
/// tracking number (3), timestamp (5, 6 bytes).
struct Header {
    char type;
    std::uint16_t stock_locate;
    std::uint16_t tracking_number;
    std::uint64_t timestamp;  ///< Nanoseconds since midnight.
};

struct SystemEvent {  // 'S', 12 bytes
    Header header;
    char event_code;  ///< 'O','S','Q','M','E','C'
};

struct StockDirectory {  // 'R', 39 bytes
    Header header;
    Stock stock;
    char market_category;
    char financial_status_indicator;
    std::uint32_t round_lot_size;
    char round_lots_only;
    char issue_classification;
    std::array<char, 2> issue_sub_type;
    char authenticity;
    char short_sale_threshold_indicator;
    char ipo_flag;
    char luld_reference_price_tier;
    char etp_flag;
    std::uint32_t etp_leverage_factor;
    char inverse_indicator;
};

struct StockTradingAction {  // 'H', 25 bytes
    Header header;
    Stock stock;
    char trading_state;  ///< 'H' halted, 'P' paused, 'Q' quotation only, 'T' trading
    char reserved;
    std::array<char, 4> reason;
};

struct RegShoRestriction {  // 'Y', 20 bytes
    Header header;
    Stock stock;
    char reg_sho_action;
};

struct MarketParticipantPosition {  // 'L', 26 bytes
    Header header;
    Mpid mpid;
    Stock stock;
    char primary_market_maker;
    char market_maker_mode;
    char market_participant_state;
};

struct MwcbDeclineLevel {  // 'V', 35 bytes; Price(8)
    Header header;
    std::uint64_t level1;
    std::uint64_t level2;
    std::uint64_t level3;
};

struct MwcbStatus {  // 'W', 12 bytes
    Header header;
    char breached_level;
};

struct IpoQuotingPeriodUpdate {  // 'K', 28 bytes
    Header header;
    Stock stock;
    std::uint32_t ipo_quotation_release_time;
    char ipo_quotation_release_qualifier;
    std::uint32_t ipo_price;
};

struct LuldAuctionCollar {  // 'J', 35 bytes
    Header header;
    Stock stock;
    std::uint32_t reference_price;
    std::uint32_t upper_collar_price;
    std::uint32_t lower_collar_price;
    std::uint32_t extension;
};

struct OperationalHalt {  // 'h', 21 bytes
    Header header;
    Stock stock;
    char market_code;
    char halt_action;
};

struct AddOrder {  // 'A' (36 bytes) and 'F' (40 bytes, with attribution)
    Header header;
    std::uint64_t order_reference_number;
    char side;  ///< 'B' buy, 'S' sell
    std::uint32_t shares;
    Stock stock;
    std::uint32_t price;  ///< Price(4)
    Mpid attribution;     ///< Spaces for 'A'
};

struct OrderExecuted {  // 'E', 31 bytes
    Header header;
    std::uint64_t order_reference_number;
    std::uint32_t executed_shares;
    std::uint64_t match_number;
};

struct OrderExecutedWithPrice {  // 'C', 36 bytes
    Header header;
    std::uint64_t order_reference_number;
    std::uint32_t executed_shares;
    std::uint64_t match_number;
    char printable;  ///< 'Y' / 'N'
    std::uint32_t execution_price;
};

struct OrderCancel {  // 'X', 23 bytes
    Header header;
    std::uint64_t order_reference_number;
    std::uint32_t cancelled_shares;
};

struct OrderDelete {  // 'D', 19 bytes
    Header header;
    std::uint64_t order_reference_number;
};

struct OrderReplace {  // 'U', 35 bytes
    Header header;
    std::uint64_t original_order_reference_number;
    std::uint64_t new_order_reference_number;
    std::uint32_t shares;
    std::uint32_t price;
};

struct Trade {  // 'P', 44 bytes (non-cross; non-displayed orders)
    Header header;
    std::uint64_t order_reference_number;  ///< Populated as zero (per spec)
    char side;
    std::uint32_t shares;
    Stock stock;
    std::uint32_t price;
    std::uint64_t match_number;
};

struct CrossTrade {  // 'Q', 40 bytes
    Header header;
    std::uint64_t shares;
    Stock stock;
    std::uint32_t cross_price;
    std::uint64_t match_number;
    char cross_type;
};

struct BrokenTrade {  // 'B', 19 bytes
    Header header;
    std::uint64_t match_number;
};

struct NetOrderImbalance {  // 'I', 50 bytes
    Header header;
    std::uint64_t paired_shares;
    std::uint64_t imbalance_shares;
    char imbalance_direction;
    Stock stock;
    std::uint32_t far_price;
    std::uint32_t near_price;
    std::uint32_t current_reference_price;
    char cross_type;
    char price_variation_indicator;
};

struct RetailInterest {  // 'N', 20 bytes
    Header header;
    Stock stock;
    char interest_flag;
};

struct DirectListingCapitalRaise {  // 'O', 48 bytes
    Header header;
    Stock stock;
    char open_eligibility_status;
    std::uint32_t minimum_allowable_price;
    std::uint32_t maximum_allowable_price;
    std::uint32_t near_execution_price;
    std::uint64_t near_execution_time;
    std::uint32_t lower_price_range_collar;
    std::uint32_t upper_price_range_collar;
};

/// Exact payload length of each message type, or 0 if the type is unknown.
[[nodiscard]] constexpr std::size_t message_length(char type) noexcept {
    switch (type) {
        case 'S':
            return 12;
        case 'R':
            return 39;
        case 'H':
            return 25;
        case 'Y':
            return 20;
        case 'L':
            return 26;
        case 'V':
            return 35;
        case 'W':
            return 12;
        case 'K':
            return 28;
        case 'J':
            return 35;
        case 'h':
            return 21;
        case 'A':
            return 36;
        case 'F':
            return 40;
        case 'E':
            return 31;
        case 'C':
            return 36;
        case 'X':
            return 23;
        case 'D':
            return 19;
        case 'U':
            return 35;
        case 'P':
            return 44;
        case 'Q':
            return 40;
        case 'B':
            return 19;
        case 'I':
            return 50;
        case 'N':
            return 20;
        case 'O':
            return 48;
        default:
            return 0;
    }
}

enum class DecodeStatus : std::uint8_t {
    Ok,
    Empty,        ///< Zero-length payload.
    UnknownType,  ///< Type not in the 5.0 spec (handler.on_unknown was called).
    BadLength,    ///< Payload length differs from the specified length.
};

namespace detail {
inline Header header(const std::byte* p) noexcept {
    return Header{.type = read_char(p),
                  .stock_locate = read_u16(p + 1),
                  .tracking_number = read_u16(p + 3),
                  .timestamp = read_u48(p + 5)};
}
}  // namespace detail

/// Decodes one ITCH message and calls `handler(const MessageStruct&)` with
/// the decoded value. Unknown types call `handler.on_unknown(type, payload)`
/// if the handler provides it. Payloads with a wrong length are rejected.
template <typename Handler>
DecodeStatus decode(std::span<const std::byte> payload, Handler&& handler) {
    if (payload.empty()) {
        return DecodeStatus::Empty;
    }
    const std::byte* p = payload.data();
    const char type = read_char(p);
    const std::size_t expected = message_length(type);
    if (expected == 0) {
        if constexpr (requires { handler.on_unknown(type, payload); }) {
            handler.on_unknown(type, payload);
        }
        return DecodeStatus::UnknownType;
    }
    if (payload.size() != expected) {
        return DecodeStatus::BadLength;
    }
    const Header h = detail::header(p);
    switch (type) {
        // Book-affecting messages first: they dominate the feed.
        case 'A':
            handler(AddOrder{.header = h,
                             .order_reference_number = read_u64(p + 11),
                             .side = read_char(p + 19),
                             .shares = read_u32(p + 20),
                             .stock = read_alpha<8>(p + 24),
                             .price = read_u32(p + 32),
                             .attribution = {' ', ' ', ' ', ' '}});
            break;
        case 'F':
            handler(AddOrder{.header = h,
                             .order_reference_number = read_u64(p + 11),
                             .side = read_char(p + 19),
                             .shares = read_u32(p + 20),
                             .stock = read_alpha<8>(p + 24),
                             .price = read_u32(p + 32),
                             .attribution = read_alpha<4>(p + 36)});
            break;
        case 'E':
            handler(OrderExecuted{.header = h,
                                  .order_reference_number = read_u64(p + 11),
                                  .executed_shares = read_u32(p + 19),
                                  .match_number = read_u64(p + 23)});
            break;
        case 'C':
            handler(OrderExecutedWithPrice{.header = h,
                                           .order_reference_number = read_u64(p + 11),
                                           .executed_shares = read_u32(p + 19),
                                           .match_number = read_u64(p + 23),
                                           .printable = read_char(p + 31),
                                           .execution_price = read_u32(p + 32)});
            break;
        case 'X':
            handler(OrderCancel{.header = h,
                                .order_reference_number = read_u64(p + 11),
                                .cancelled_shares = read_u32(p + 19)});
            break;
        case 'D':
            handler(OrderDelete{.header = h, .order_reference_number = read_u64(p + 11)});
            break;
        case 'U':
            handler(OrderReplace{.header = h,
                                 .original_order_reference_number = read_u64(p + 11),
                                 .new_order_reference_number = read_u64(p + 19),
                                 .shares = read_u32(p + 27),
                                 .price = read_u32(p + 31)});
            break;
        case 'P':
            handler(Trade{.header = h,
                          .order_reference_number = read_u64(p + 11),
                          .side = read_char(p + 19),
                          .shares = read_u32(p + 20),
                          .stock = read_alpha<8>(p + 24),
                          .price = read_u32(p + 32),
                          .match_number = read_u64(p + 36)});
            break;
        case 'Q':
            handler(CrossTrade{.header = h,
                               .shares = read_u64(p + 11),
                               .stock = read_alpha<8>(p + 19),
                               .cross_price = read_u32(p + 27),
                               .match_number = read_u64(p + 31),
                               .cross_type = read_char(p + 39)});
            break;
        case 'B':
            handler(BrokenTrade{.header = h, .match_number = read_u64(p + 11)});
            break;
        case 'S':
            handler(SystemEvent{.header = h, .event_code = read_char(p + 11)});
            break;
        case 'R':
            handler(StockDirectory{.header = h,
                                   .stock = read_alpha<8>(p + 11),
                                   .market_category = read_char(p + 19),
                                   .financial_status_indicator = read_char(p + 20),
                                   .round_lot_size = read_u32(p + 21),
                                   .round_lots_only = read_char(p + 25),
                                   .issue_classification = read_char(p + 26),
                                   .issue_sub_type = read_alpha<2>(p + 27),
                                   .authenticity = read_char(p + 29),
                                   .short_sale_threshold_indicator = read_char(p + 30),
                                   .ipo_flag = read_char(p + 31),
                                   .luld_reference_price_tier = read_char(p + 32),
                                   .etp_flag = read_char(p + 33),
                                   .etp_leverage_factor = read_u32(p + 34),
                                   .inverse_indicator = read_char(p + 38)});
            break;
        case 'H':
            handler(StockTradingAction{.header = h,
                                       .stock = read_alpha<8>(p + 11),
                                       .trading_state = read_char(p + 19),
                                       .reserved = read_char(p + 20),
                                       .reason = read_alpha<4>(p + 21)});
            break;
        case 'Y':
            handler(RegShoRestriction{
                .header = h, .stock = read_alpha<8>(p + 11), .reg_sho_action = read_char(p + 19)});
            break;
        case 'L':
            handler(MarketParticipantPosition{.header = h,
                                              .mpid = read_alpha<4>(p + 11),
                                              .stock = read_alpha<8>(p + 15),
                                              .primary_market_maker = read_char(p + 23),
                                              .market_maker_mode = read_char(p + 24),
                                              .market_participant_state = read_char(p + 25)});
            break;
        case 'V':
            handler(MwcbDeclineLevel{.header = h,
                                     .level1 = read_u64(p + 11),
                                     .level2 = read_u64(p + 19),
                                     .level3 = read_u64(p + 27)});
            break;
        case 'W':
            handler(MwcbStatus{.header = h, .breached_level = read_char(p + 11)});
            break;
        case 'K':
            handler(IpoQuotingPeriodUpdate{.header = h,
                                           .stock = read_alpha<8>(p + 11),
                                           .ipo_quotation_release_time = read_u32(p + 19),
                                           .ipo_quotation_release_qualifier = read_char(p + 23),
                                           .ipo_price = read_u32(p + 24)});
            break;
        case 'J':
            handler(LuldAuctionCollar{.header = h,
                                      .stock = read_alpha<8>(p + 11),
                                      .reference_price = read_u32(p + 19),
                                      .upper_collar_price = read_u32(p + 23),
                                      .lower_collar_price = read_u32(p + 27),
                                      .extension = read_u32(p + 31)});
            break;
        case 'h':
            handler(OperationalHalt{.header = h,
                                    .stock = read_alpha<8>(p + 11),
                                    .market_code = read_char(p + 19),
                                    .halt_action = read_char(p + 20)});
            break;
        case 'I':
            handler(NetOrderImbalance{.header = h,
                                      .paired_shares = read_u64(p + 11),
                                      .imbalance_shares = read_u64(p + 19),
                                      .imbalance_direction = read_char(p + 27),
                                      .stock = read_alpha<8>(p + 28),
                                      .far_price = read_u32(p + 36),
                                      .near_price = read_u32(p + 40),
                                      .current_reference_price = read_u32(p + 44),
                                      .cross_type = read_char(p + 48),
                                      .price_variation_indicator = read_char(p + 49)});
            break;
        case 'N':
            handler(RetailInterest{
                .header = h, .stock = read_alpha<8>(p + 11), .interest_flag = read_char(p + 19)});
            break;
        case 'O':
            handler(DirectListingCapitalRaise{.header = h,
                                              .stock = read_alpha<8>(p + 11),
                                              .open_eligibility_status = read_char(p + 19),
                                              .minimum_allowable_price = read_u32(p + 20),
                                              .maximum_allowable_price = read_u32(p + 24),
                                              .near_execution_price = read_u32(p + 28),
                                              .near_execution_time = read_u64(p + 32),
                                              .lower_price_range_collar = read_u32(p + 40),
                                              .upper_price_range_collar = read_u32(p + 44)});
            break;
        default:
            break;  // unreachable: message_length() covers exactly these types
    }
    return DecodeStatus::Ok;
}

}  // namespace hte::itch
