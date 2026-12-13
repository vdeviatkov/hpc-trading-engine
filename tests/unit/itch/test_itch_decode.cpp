#include <gtest/gtest.h>

#include <string>
#include <variant>
#include <vector>

#include "hte/itch/binary_file.hpp"
#include "hte/itch/itch_messages.hpp"

#include "itch_test_builder.hpp"

namespace hte::itch {
namespace {

using test::MessageBuilder;

/// Decodes one message and returns the decoded struct of type T.
template <typename T>
T decode_as(const MessageBuilder& m) {
    std::optional<T> result;
    const DecodeStatus status = decode(m.bytes(), [&](const auto& msg) {
        if constexpr (std::is_same_v<std::decay_t<decltype(msg)>, T>) {
            result = msg;
        }
    });
    EXPECT_EQ(status, DecodeStatus::Ok);
    EXPECT_TRUE(result.has_value());
    return result.value_or(T{});
}

constexpr std::uint64_t kTs = 0x0000123456789ABCULL;  // uses all 6 timestamp bytes

struct UnknownCounter {
    int unknown = 0;
    void operator()(const auto&) {}
    void on_unknown(char, std::span<const std::byte>) { ++unknown; }
};

void expect_header(const Header& h, char type, std::uint16_t locate, std::uint16_t tracking) {
    EXPECT_EQ(h.type, type);
    EXPECT_EQ(h.stock_locate, locate);
    EXPECT_EQ(h.tracking_number, tracking);
    EXPECT_EQ(h.timestamp, kTs);
}

TEST(ItchDecode, MessageLengthsMatchSpecification) {
    // Last field offset + length from the spec's tables.
    const std::vector<std::pair<char, std::size_t>> expected{
        {'S', 12}, {'R', 39}, {'H', 25}, {'Y', 20}, {'L', 26}, {'V', 35}, {'W', 12}, {'K', 28},
        {'J', 35}, {'h', 21}, {'A', 36}, {'F', 40}, {'E', 31}, {'C', 36}, {'X', 23}, {'D', 19},
        {'U', 35}, {'P', 44}, {'Q', 40}, {'B', 19}, {'I', 50}, {'N', 20}, {'O', 48}};
    for (const auto& [type, length] : expected) {
        EXPECT_EQ(message_length(type), length) << type;
    }
    EXPECT_EQ(message_length('T'), 0U);  // not part of 5.0
    EXPECT_EQ(message_length('Z'), 0U);
}

TEST(ItchDecode, SystemEvent) {
    MessageBuilder m{'S', 12};
    m.header(0, 7, kTs).ch(11, 'Q');
    const auto e = decode_as<SystemEvent>(m);
    expect_header(e.header, 'S', 0, 7);
    EXPECT_EQ(e.event_code, 'Q');
}

TEST(ItchDecode, StockDirectory) {
    MessageBuilder m{'R', 39};
    m.header(42, 1, kTs).alpha(11, 8, "AAPL").ch(19, 'Q').ch(20, 'N').u32(21, 100).ch(25, 'N');
    m.ch(26, 'C').alpha(27, 2, "Z").ch(29, 'P').ch(30, 'N').ch(31, ' ').ch(32, '1').ch(33, 'N');
    m.u32(34, 3).ch(38, 'N');
    const auto r = decode_as<StockDirectory>(m);
    expect_header(r.header, 'R', 42, 1);
    EXPECT_EQ(trimmed(r.stock), "AAPL");
    EXPECT_EQ(r.market_category, 'Q');
    EXPECT_EQ(r.financial_status_indicator, 'N');
    EXPECT_EQ(r.round_lot_size, 100U);
    EXPECT_EQ(r.issue_classification, 'C');
    EXPECT_EQ(trimmed(r.issue_sub_type), "Z");
    EXPECT_EQ(r.authenticity, 'P');
    EXPECT_EQ(r.luld_reference_price_tier, '1');
    EXPECT_EQ(r.etp_leverage_factor, 3U);
    EXPECT_EQ(r.inverse_indicator, 'N');
}

TEST(ItchDecode, AddOrderWithAndWithoutAttribution) {
    const auto a = decode_as<AddOrder>(
        test::add_order(5, kTs, 0x0102030405060708ULL, 'B', 1500, "MSFT", 1'046'200));
    expect_header(a.header, 'A', 5, 0);
    EXPECT_EQ(a.order_reference_number, 0x0102030405060708ULL);
    EXPECT_EQ(a.side, 'B');
    EXPECT_EQ(a.shares, 1500U);
    EXPECT_EQ(trimmed(a.stock), "MSFT");
    EXPECT_EQ(a.price, 1'046'200U);  // 104.6200
    EXPECT_EQ(trimmed(a.attribution), "");

    MessageBuilder f{'F', 40};
    f.header(5, 2, kTs).u64(11, 9).ch(19, 'S').u32(20, 10).alpha(24, 8, "SPY").u32(32, 2'650'700);
    f.alpha(36, 4, "NSDQ");
    const auto fa = decode_as<AddOrder>(f);
    EXPECT_EQ(fa.header.type, 'F');
    EXPECT_EQ(fa.side, 'S');
    EXPECT_EQ(trimmed(fa.attribution), "NSDQ");
}

TEST(ItchDecode, ExecutionCancelDeleteReplace) {
    const auto e = decode_as<OrderExecuted>(test::executed(3, kTs, 77, 100, 0xAABBCCDDEEFF0011ULL));
    EXPECT_EQ(e.order_reference_number, 77U);
    EXPECT_EQ(e.executed_shares, 100U);
    EXPECT_EQ(e.match_number, 0xAABBCCDDEEFF0011ULL);

    MessageBuilder c{'C', 36};
    c.header(3, 0, kTs).u64(11, 78).u32(19, 50).u64(23, 999).ch(31, 'N').u32(32, 1'632'400);
    const auto cp = decode_as<OrderExecutedWithPrice>(c);
    EXPECT_EQ(cp.order_reference_number, 78U);
    EXPECT_EQ(cp.executed_shares, 50U);
    EXPECT_EQ(cp.match_number, 999U);
    EXPECT_EQ(cp.printable, 'N');
    EXPECT_EQ(cp.execution_price, 1'632'400U);

    const auto x = decode_as<OrderCancel>(test::cancel(3, kTs, 79, 25));
    EXPECT_EQ(x.order_reference_number, 79U);
    EXPECT_EQ(x.cancelled_shares, 25U);

    const auto d = decode_as<OrderDelete>(test::order_delete(3, kTs, 80));
    EXPECT_EQ(d.order_reference_number, 80U);

    const auto u = decode_as<OrderReplace>(test::replace(3, kTs, 81, 82, 300, 1'000'100));
    EXPECT_EQ(u.original_order_reference_number, 81U);
    EXPECT_EQ(u.new_order_reference_number, 82U);
    EXPECT_EQ(u.shares, 300U);
    EXPECT_EQ(u.price, 1'000'100U);
}

TEST(ItchDecode, TradeMessages) {
    MessageBuilder p{'P', 44};
    p.header(9, 0, kTs).u64(11, 0).ch(19, 'B').u32(20, 200).alpha(24, 8, "QQQ").u32(32, 1'633'900);
    p.u64(36, 12345);
    const auto t = decode_as<Trade>(p);
    EXPECT_EQ(t.side, 'B');
    EXPECT_EQ(t.shares, 200U);
    EXPECT_EQ(trimmed(t.stock), "QQQ");
    EXPECT_EQ(t.price, 1'633'900U);
    EXPECT_EQ(t.match_number, 12345U);

    MessageBuilder q{'Q', 40};
    q.header(9, 0, kTs).u64(11, 5'000'000'000ULL).alpha(19, 8, "QQQ").u32(27, 1'657'700);
    q.u64(31, 777).ch(39, 'C');
    const auto cross = decode_as<CrossTrade>(q);
    EXPECT_EQ(cross.shares, 5'000'000'000ULL);  // 8-byte shares field
    EXPECT_EQ(cross.cross_price, 1'657'700U);
    EXPECT_EQ(cross.match_number, 777U);
    EXPECT_EQ(cross.cross_type, 'C');

    MessageBuilder b{'B', 19};
    b.header(9, 0, kTs).u64(11, 777);
    EXPECT_EQ(decode_as<BrokenTrade>(b).match_number, 777U);
}

TEST(ItchDecode, AdministrativeMessages) {
    MessageBuilder h{'H', 25};
    h.header(4, 0, kTs).alpha(11, 8, "TSLA").ch(19, 'T').ch(20, ' ').alpha(21, 4, "    ");
    EXPECT_EQ(decode_as<StockTradingAction>(h).trading_state, 'T');

    MessageBuilder y{'Y', 20};
    y.header(4, 0, kTs).alpha(11, 8, "TSLA").ch(19, '1');
    EXPECT_EQ(decode_as<RegShoRestriction>(y).reg_sho_action, '1');

    MessageBuilder l{'L', 26};
    l.header(4, 0, kTs)
        .alpha(11, 4, "GSCO")
        .alpha(15, 8, "TSLA")
        .ch(23, 'Y')
        .ch(24, 'N')
        .ch(25, 'A');
    const auto pos = decode_as<MarketParticipantPosition>(l);
    EXPECT_EQ(trimmed(pos.mpid), "GSCO");
    EXPECT_EQ(trimmed(pos.stock), "TSLA");
    EXPECT_EQ(pos.market_participant_state, 'A');

    MessageBuilder v{'V', 35};
    v.header(0, 0, kTs).u64(11, 1).u64(19, 2).u64(27, 3);
    const auto mwcb = decode_as<MwcbDeclineLevel>(v);
    EXPECT_EQ(mwcb.level1 + mwcb.level2 + mwcb.level3, 6U);

    MessageBuilder w{'W', 12};
    w.header(0, 0, kTs).ch(11, '2');
    EXPECT_EQ(decode_as<MwcbStatus>(w).breached_level, '2');

    MessageBuilder k{'K', 28};
    k.header(4, 0, kTs).alpha(11, 8, "NEWCO").u32(19, 37800).ch(23, 'A').u32(24, 200'000);
    const auto ipo = decode_as<IpoQuotingPeriodUpdate>(k);
    EXPECT_EQ(ipo.ipo_quotation_release_time, 37800U);
    EXPECT_EQ(ipo.ipo_price, 200'000U);

    MessageBuilder j{'J', 35};
    j.header(4, 0, kTs).alpha(11, 8, "TSLA").u32(19, 100).u32(23, 110).u32(27, 90).u32(31, 2);
    const auto collar = decode_as<LuldAuctionCollar>(j);
    EXPECT_EQ(collar.upper_collar_price, 110U);
    EXPECT_EQ(collar.lower_collar_price, 90U);
    EXPECT_EQ(collar.extension, 2U);

    MessageBuilder hh{'h', 21};
    hh.header(4, 0, kTs).alpha(11, 8, "TSLA").ch(19, 'Q').ch(20, 'H');
    EXPECT_EQ(decode_as<OperationalHalt>(hh).halt_action, 'H');

    MessageBuilder i{'I', 50};
    i.header(4, 0, kTs).u64(11, 1000).u64(19, 200).ch(27, 'B').alpha(28, 8, "TSLA").u32(36, 1);
    i.u32(40, 2).u32(44, 3).ch(48, 'O').ch(49, 'L');
    const auto noii = decode_as<NetOrderImbalance>(i);
    EXPECT_EQ(noii.paired_shares, 1000U);
    EXPECT_EQ(noii.imbalance_direction, 'B');
    EXPECT_EQ(noii.current_reference_price, 3U);
    EXPECT_EQ(noii.price_variation_indicator, 'L');

    MessageBuilder n{'N', 20};
    n.header(4, 0, kTs).alpha(11, 8, "TSLA").ch(19, 'A');
    EXPECT_EQ(decode_as<RetailInterest>(n).interest_flag, 'A');

    MessageBuilder o{'O', 48};
    o.header(4, 0, kTs).alpha(11, 8, "DLCR").ch(19, 'Y').u32(20, 1).u32(24, 2).u32(28, 3);
    o.u64(32, 4).u32(40, 5).u32(44, 6);
    const auto dl = decode_as<DirectListingCapitalRaise>(o);
    EXPECT_EQ(dl.near_execution_time, 4U);
    EXPECT_EQ(dl.upper_price_range_collar, 6U);
}

TEST(ItchDecode, RejectsBadLengthAndUnknownTypes) {
    auto bytes = test::order_delete(1, kTs, 5).vector();
    bytes.push_back(std::byte{0});
    int calls = 0;
    EXPECT_EQ(decode(std::span<const std::byte>{bytes}, [&](const auto&) { ++calls; }),
              DecodeStatus::BadLength);
    EXPECT_EQ(decode(std::span<const std::byte>{bytes}.first(10), [&](const auto&) { ++calls; }),
              DecodeStatus::BadLength);
    EXPECT_EQ(calls, 0);

    UnknownCounter counter;
    const std::vector<std::byte> t{std::byte{'T'}, std::byte{0}, std::byte{0}, std::byte{0}};
    EXPECT_EQ(decode(std::span<const std::byte>{t}, counter), DecodeStatus::UnknownType);
    EXPECT_EQ(counter.unknown, 1);
    EXPECT_EQ(decode(std::span<const std::byte>{}, counter), DecodeStatus::Empty);
}

TEST(BinaryFile, IteratesFramesAndDetectsEndAndTruncation) {
    const std::vector<MessageBuilder> messages{test::order_delete(1, 1, 10),
                                               test::cancel(1, 2, 11, 5)};
    const auto with_end = test::binary_file(messages, true);
    BinaryFileReader reader{with_end};
    std::span<const std::byte> payload;
    ASSERT_EQ(reader.next(payload), FrameStatus::Message);
    EXPECT_EQ(payload.size(), 19U);
    ASSERT_EQ(reader.next(payload), FrameStatus::Message);
    EXPECT_EQ(payload.size(), 23U);
    EXPECT_EQ(reader.next(payload), FrameStatus::EndOfSession);

    const auto without_end = test::binary_file(messages, false);
    BinaryFileReader open_ended{without_end};
    open_ended.next(payload);
    open_ended.next(payload);
    EXPECT_EQ(open_ended.next(payload), FrameStatus::EndOfData);

    for (std::size_t cut = 1; cut < without_end.size(); ++cut) {
        if (cut == 21) {
            continue;  // exactly one complete frame
        }
        BinaryFileReader truncated{std::span{without_end}.first(cut)};
        FrameStatus status;
        while ((status = truncated.next(payload)) == FrameStatus::Message) {
        }
        EXPECT_EQ(status, FrameStatus::Truncated) << "cut at " << cut;
    }
}

}  // namespace
}  // namespace hte::itch
