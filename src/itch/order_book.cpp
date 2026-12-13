#include "hte/itch/order_book.hpp"

#include <algorithm>
#include <format>

namespace hte::itch {

namespace {

/// Index of the first entry with key >= `key` in a vector sorted ascending.
/// Activity concentrates at the back (the touch), so scan a few entries from
/// the back before binary searching (same trade-off as the pooled matching
/// engine; see docs/benchmarks/phase3.md).
template <typename Refs>
std::size_t lower_bound_from_back(const Refs& refs, std::int64_t key) noexcept {
    constexpr std::size_t kLinearScan = 8;
    const std::size_t n = refs.size();
    const std::size_t stop = n > kLinearScan ? n - kLinearScan : 0;
    std::size_t i = n;
    while (i > stop && refs[i - 1].key >= key) {
        --i;
    }
    if (i > stop || stop == 0) {
        return i;
    }
    const auto it =
        std::lower_bound(refs.begin(), refs.begin() + static_cast<std::ptrdiff_t>(stop), key,
                         [](const auto& ref, std::int64_t k) { return ref.key < k; });
    return static_cast<std::size_t>(it - refs.begin());
}

}  // namespace

template <typename Index>
BasicOrderBook<Index>::BasicOrderBook(const OrderBookConfig& config)
    : orders_(config.max_orders),
      levels_(config.max_orders),  // each live level holds >= 1 order
      index_(config.max_orders),
      stocks_(1U << 16) {
    for (std::uint32_t i = 0; i < config.max_orders; ++i) {
        orders_[i].next = i + 1 < config.max_orders ? i + 1 : kNil;
        levels_[i].head = i + 1 < config.max_orders ? i + 1 : kNil;
    }
    free_order_ = config.max_orders > 0 ? 0 : kNil;
    free_level_ = config.max_orders > 0 ? 0 : kNil;
}

template <typename Index>
typename BasicOrderBook<Index>::Stock& BasicOrderBook<Index>::stock(std::uint16_t locate) {
    return stocks_[locate];
}

template <typename Index>
std::uint32_t BasicOrderBook<Index>::find_order(std::uint64_t reference) noexcept {
    if (reference == OrderId::kInvalidValue) {
        return kNil;
    }
    const std::uint32_t node = index_.find(OrderId{reference});
    return node == Index::kNotFound ? kNil : node;
}

template <typename Index>
void BasicOrderBook<Index>::add(std::uint16_t locate, char side, std::uint64_t reference,
                                std::uint32_t shares, std::uint32_t price) {
    if (side != 'B' && side != 'S') {
        ++stats_.invalid_side;
        return;
    }
    if (find_order(reference) != kNil || reference == OrderId::kInvalidValue) {
        ++stats_.duplicate_order;
        return;
    }
    if (free_order_ == kNil || !index_.can_insert(OrderId{reference})) {
        ++stats_.capacity_exceeded;
        return;
    }
    stats_.max_reference = std::max(stats_.max_reference, reference);

    auto& refs = stock(locate).sides[side_index(side)];
    const std::int64_t key = key_of(side, price);
    const std::size_t pos = lower_bound_from_back(refs, key);
    std::uint32_t level_index = kNil;
    if (pos < refs.size() && refs[pos].key == key) {
        level_index = refs[pos].level;
    } else {
        level_index = free_level_;
        Level& level = levels_[level_index];
        free_level_ = level.head;
        level = Level{.shares = 0,
                      .price = price,
                      .head = kNil,
                      .tail = kNil,
                      .orders = 0,
                      .locate = locate,
                      .side = side};
        refs.insert(refs.begin() + static_cast<std::ptrdiff_t>(pos),
                    LevelRef{.key = key, .level = level_index});
        stats_.peak_levels = std::max<std::uint64_t>(stats_.peak_levels, ++live_levels_);
    }

    const std::uint32_t node = free_order_;
    free_order_ = orders_[node].next;
    Level& level = levels_[level_index];
    orders_[node] = Order{.reference = reference,
                          .shares = shares,
                          .level = level_index,
                          .prev = level.tail,
                          .next = kNil};
    if (level.tail != kNil) {
        orders_[level.tail].next = node;
    } else {
        level.head = node;
    }
    level.tail = node;
    level.shares += shares;
    ++level.orders;
    index_.insert(OrderId{reference}, node);
    stats_.peak_orders = std::max<std::uint64_t>(stats_.peak_orders, index_.size());
}

template <typename Index>
void BasicOrderBook<Index>::remove(std::uint32_t node) {
    Order& order = orders_[node];
    const std::uint32_t level_index = order.level;
    Level& level = levels_[level_index];
    if (order.prev != kNil) {
        orders_[order.prev].next = order.next;
    } else {
        level.head = order.next;
    }
    if (order.next != kNil) {
        orders_[order.next].prev = order.prev;
    } else {
        level.tail = order.prev;
    }
    level.shares -= order.shares;
    --level.orders;
    index_.erase(OrderId{order.reference});
    order.next = free_order_;
    free_order_ = node;

    if (level.head == kNil) {
        auto& refs = stock(level.locate).sides[side_index(level.side)];
        const std::size_t pos = lower_bound_from_back(refs, key_of(level.side, level.price));
        refs.erase(refs.begin() + static_cast<std::ptrdiff_t>(pos));
        level.head = free_level_;
        free_level_ = level_index;
        --live_levels_;
    }
}

template <typename Index>
void BasicOrderBook<Index>::reduce(std::uint64_t reference, std::uint32_t shares) {
    const std::uint32_t node = find_order(reference);
    if (node == kNil) {
        ++stats_.unknown_order;
        return;
    }
    Order& order = orders_[node];
    if (shares > order.shares) {
        ++stats_.overfill;
        remove(node);  // the order cannot have shares left; drop it
        return;
    }
    if (shares == order.shares) {
        remove(node);
        return;
    }
    order.shares -= shares;
    levels_[order.level].shares -= shares;
}

template <typename Index>
void BasicOrderBook<Index>::operator()(const AddOrder& m) {
    ++stats_.adds;
    add(m.header.stock_locate, m.side, m.order_reference_number, m.shares, m.price);
}

template <typename Index>
void BasicOrderBook<Index>::operator()(const OrderExecuted& m) {
    ++stats_.executions;
    reduce(m.order_reference_number, m.executed_shares);
}

template <typename Index>
void BasicOrderBook<Index>::operator()(const OrderExecutedWithPrice& m) {
    ++stats_.executions;
    reduce(m.order_reference_number, m.executed_shares);
}

template <typename Index>
void BasicOrderBook<Index>::operator()(const OrderCancel& m) {
    ++stats_.cancels;
    reduce(m.order_reference_number, m.cancelled_shares);
}

template <typename Index>
void BasicOrderBook<Index>::operator()(const OrderDelete& m) {
    ++stats_.deletes;
    const std::uint32_t node = find_order(m.order_reference_number);
    if (node == kNil) {
        ++stats_.unknown_order;
        return;
    }
    remove(node);
}

template <typename Index>
void BasicOrderBook<Index>::operator()(const OrderReplace& m) {
    ++stats_.replaces;
    const std::uint32_t node = find_order(m.original_order_reference_number);
    if (node == kNil) {
        ++stats_.unknown_order;
        return;
    }
    // Side and stock are retained from the original order (spec 1.4.5).
    const Level& level = levels_[orders_[node].level];
    const std::uint16_t locate = level.locate;
    const char side = level.side;
    remove(node);
    add(locate, side, m.new_order_reference_number, m.shares, m.price);
}

template <typename Index>
void BasicOrderBook<Index>::operator()(const StockDirectory& m) {
    Stock& s = stock(m.header.stock_locate);
    s.symbol = m.stock;
    s.has_symbol = true;
}

template <typename Index>
std::optional<PriceLevel> BasicOrderBook<Index>::best_bid(std::uint16_t locate) const noexcept {
    const auto& refs = stocks_[locate].sides[0];
    if (refs.empty()) {
        return std::nullopt;
    }
    const Level& l = levels_[refs.back().level];
    return PriceLevel{.price = l.price, .shares = l.shares, .orders = l.orders};
}

template <typename Index>
std::optional<PriceLevel> BasicOrderBook<Index>::best_ask(std::uint16_t locate) const noexcept {
    const auto& refs = stocks_[locate].sides[1];
    if (refs.empty()) {
        return std::nullopt;
    }
    const Level& l = levels_[refs.back().level];
    return PriceLevel{.price = l.price, .shares = l.shares, .orders = l.orders};
}

template <typename Index>
std::size_t BasicOrderBook<Index>::depth(std::uint16_t locate, char side,
                                         std::span<PriceLevel> out) const noexcept {
    const auto& refs = stocks_[locate].sides[side_index(side)];
    std::size_t count = 0;
    for (auto it = refs.rbegin(); it != refs.rend() && count < out.size(); ++it, ++count) {
        const Level& l = levels_[it->level];
        out[count] = PriceLevel{.price = l.price, .shares = l.shares, .orders = l.orders};
    }
    return count;
}

template <typename Index>
std::string_view BasicOrderBook<Index>::symbol(std::uint16_t locate) const noexcept {
    const Stock& s = stocks_[locate];
    return s.has_symbol ? trimmed(s.symbol) : std::string_view{};
}

template <typename Index>
std::optional<std::uint16_t> BasicOrderBook<Index>::find_locate(
    std::string_view name) const noexcept {
    for (std::size_t i = 0; i < stocks_.size(); ++i) {
        if (stocks_[i].has_symbol && trimmed(stocks_[i].symbol) == name) {
            return static_cast<std::uint16_t>(i);
        }
    }
    return std::nullopt;
}

template <typename Index>
std::size_t BasicOrderBook<Index>::crossed_stocks() const noexcept {
    std::size_t crossed = 0;
    for (const Stock& s : stocks_) {
        if (!s.sides[0].empty() && !s.sides[1].empty() &&
            levels_[s.sides[0].back().level].price >= levels_[s.sides[1].back().level].price) {
            ++crossed;
        }
    }
    return crossed;
}

template <typename Index>
std::optional<std::string> BasicOrderBook<Index>::find_invariant_violation() const {
    std::size_t orders_seen = 0;
    std::size_t levels_seen = 0;
    for (std::size_t locate = 0; locate < stocks_.size(); ++locate) {
        for (std::size_t side = 0; side < 2; ++side) {
            const auto& refs = stocks_[locate].sides[side];
            for (std::size_t i = 0; i < refs.size(); ++i) {
                if (i > 0 && refs[i - 1].key >= refs[i].key) {
                    return std::format("locate {} side {} levels not sorted", locate, side);
                }
                const Level& level = levels_[refs[i].level];
                ++levels_seen;
                if (level.locate != locate || side_index(level.side) != side ||
                    key_of(level.side, level.price) != refs[i].key) {
                    return std::format("level {} metadata inconsistent", refs[i].level);
                }
                std::uint64_t shares = 0;
                std::uint32_t count = 0;
                std::uint32_t prev = kNil;
                for (std::uint32_t n = level.head; n != kNil; n = orders_[n].next) {
                    const Order& order = orders_[n];
                    if (order.prev != prev || order.level != refs[i].level || order.shares == 0) {
                        return std::format("order {} inconsistent", order.reference);
                    }
                    if (index_.find(OrderId{order.reference}) != n) {
                        return std::format("order {} index entry stale", order.reference);
                    }
                    shares += order.shares;
                    ++count;
                    ++orders_seen;
                    prev = n;
                }
                if (count == 0 || level.tail != prev || shares != level.shares ||
                    count != level.orders) {
                    return std::format("level {} totals inconsistent", refs[i].level);
                }
            }
        }
    }
    if (orders_seen != index_.size()) {
        return std::format("index holds {} orders, books hold {}", index_.size(), orders_seen);
    }
    if (levels_seen != live_levels_) {
        return std::format("{} levels counted, {} tracked", levels_seen, live_levels_);
    }
    return std::nullopt;
}

template class BasicOrderBook<BasicPagedOrderIndex<12>>;
template class BasicOrderBook<BasicPagedOrderIndex<16>>;
template class BasicOrderBook<BasicOrderIndex<IdentityHash>>;
template class BasicOrderBook<BasicOrderIndex<MixHash>>;

}  // namespace hte::itch
