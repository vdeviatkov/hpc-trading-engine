#include "hte/matching/pooled_matching_engine.hpp"

#include <algorithm>
#include <cassert>
#include <format>

#include "hte/core/decimal.hpp"

namespace hte {

namespace {

bool crosses(Side side, std::optional<Price> limit, Price resting_price) noexcept {
    if (!limit) {
        return true;
    }
    return side == Side::Buy ? resting_price <= *limit : resting_price >= *limit;
}

}  // namespace

PooledMatchingEngine::PooledMatchingEngine(const PooledMatchingEngineConfig& config)
    : config_{config},
      orders_(config.max_orders),
      levels_(config.max_orders),  // a level holds >= 1 order, so this always suffices
      index_(config.max_orders) {
    // Thread the free lists through the (value-initialized, hence pre-faulted)
    // pools in ascending order so early allocations are contiguous.
    for (std::uint32_t i = 0; i < config.max_orders; ++i) {
        orders_[i].next = i + 1 < config.max_orders ? i + 1 : kNil;
        levels_[i].head = i + 1 < config.max_orders ? i + 1 : kNil;
    }
    free_order_head_ = config.max_orders > 0 ? 0 : kNil;
    free_level_head_ = config.max_orders > 0 ? 0 : kNil;
}

std::expected<void, EngineError> PooledMatchingEngine::add_instrument(
    const Instrument& instrument) {
    if (book_index(instrument.id) != kNil) {
        return std::unexpected(EngineError::DuplicateInstrument);
    }
    Book book{.id = instrument.id, .spec = instrument.spec, .sides = {}};
    for (auto& side : book.sides) {
        side.reserve(config_.max_levels_per_side);
    }
    if (instrument.id.value() >= book_by_instrument_.size()) {
        book_by_instrument_.resize(static_cast<std::size_t>(instrument.id.value()) + 1, kNil);
    }
    book_by_instrument_[instrument.id.value()] = static_cast<std::uint32_t>(books_.size());
    books_.push_back(std::move(book));
    return {};
}

std::uint32_t PooledMatchingEngine::book_index(InstrumentId instrument) const noexcept {
    return instrument.value() < book_by_instrument_.size() ? book_by_instrument_[instrument.value()]
                                                           : kNil;
}

std::size_t PooledMatchingEngine::lower_bound(const std::vector<LevelRef>& side,
                                              std::int64_t key) noexcept {
    // Most activity is near the touch (the back): scan a few entries from the
    // back before falling back to binary search.
    constexpr std::size_t kLinearScan = 8;
    const std::size_t n = side.size();
    const std::size_t stop = n > kLinearScan ? n - kLinearScan : 0;
    std::size_t i = n;
    while (i > stop && side[i - 1].key >= key) {
        --i;
    }
    if (i > stop || stop == 0) {
        return i;
    }
    const auto it =
        std::lower_bound(side.begin(), side.begin() + static_cast<std::ptrdiff_t>(stop), key,
                         [](const LevelRef& ref, std::int64_t k) { return ref.key < k; });
    return static_cast<std::size_t>(it - side.begin());
}

bool PooledMatchingEngine::has_level(const Book& book, Side side, Price price) const noexcept {
    const auto& refs = book.sides[side_index(side)];
    const std::int64_t key = level_key(side, price);
    const std::size_t pos = lower_bound(refs, key);
    return pos < refs.size() && refs[pos].key == key;
}

std::uint32_t PooledMatchingEngine::allocate_order() noexcept {
    const std::uint32_t node = free_order_head_;
    assert(node != kNil);
    free_order_head_ = orders_[node].next;
    return node;
}

void PooledMatchingEngine::free_order(std::uint32_t node) noexcept {
    orders_[node] = OrderNode{};
    orders_[node].next = free_order_head_;
    free_order_head_ = node;
}

std::uint32_t PooledMatchingEngine::allocate_level() noexcept {
    const std::uint32_t level = free_level_head_;
    assert(level != kNil);
    free_level_head_ = levels_[level].head;
    return level;
}

void PooledMatchingEngine::free_level(std::uint32_t level) noexcept {
    levels_[level] = Level{};
    levels_[level].head = free_level_head_;
    free_level_head_ = level;
}

void PooledMatchingEngine::submit(const NewOrder& order, std::vector<MatchEvent>& out) {
    const auto reject = [&](RejectReason reason) {
        out.emplace_back(OrderRejected{.order = order.id, .reason = reason});
    };

    if (!order.id.is_valid()) {
        return reject(RejectReason::InvalidOrderId);
    }
    if (index_.find(order.id) != OrderIndex::kNotFound) {
        return reject(RejectReason::DuplicateOrderId);
    }
    const std::uint32_t book_idx = book_index(order.instrument);
    if (book_idx == kNil) {
        return reject(RejectReason::UnknownInstrument);
    }
    const Book& book = books_[book_idx];
    const bool is_market = order.type == OrderType::Market;
    if (is_market && order.time_in_force == TimeInForce::GoodTillCancel) {
        return reject(RejectReason::InvalidTimeInForce);
    }
    if (!is_market && !is_valid_price(book.spec, order.price)) {
        return reject(RejectReason::InvalidPrice);
    }
    if (!is_valid_order_quantity(book.spec, order.quantity)) {
        return reject(RejectReason::InvalidQuantity);
    }
    if (order.time_in_force == TimeInForce::GoodTillCancel &&
        (free_order_head_ == kNil ||
         (book.sides[side_index(order.side)].size() >= config_.max_levels_per_side &&
          !has_level(book, order.side, order.price)))) {
        return reject(RejectReason::CapacityExceeded);
    }

    out.emplace_back(OrderAccepted{.order = order.id});

    const std::optional<Price> limit = is_market ? std::nullopt : std::optional{order.price};
    if (order.time_in_force == TimeInForce::FillOrKill &&
        !can_fill(book, order.side, limit, order.quantity)) {
        out.emplace_back(OrderCanceled{.order = order.id,
                                       .canceled_quantity = order.quantity,
                                       .reason = CancelReason::Expired});
        return;
    }

    const Quantity remaining = match(book_idx, order.id, order.side, limit, order.quantity, out);
    if (remaining.is_zero()) {
        return;
    }
    if (order.time_in_force == TimeInForce::GoodTillCancel) {
        rest(book_idx, order.id, order.side, order.price, remaining);
    } else {
        out.emplace_back(OrderCanceled{
            .order = order.id, .canceled_quantity = remaining, .reason = CancelReason::Expired});
    }
}

void PooledMatchingEngine::cancel(OrderId id, std::vector<MatchEvent>& out) {
    const std::uint32_t node = id.is_valid() ? index_.find(id) : OrderIndex::kNotFound;
    if (node == OrderIndex::kNotFound) {
        out.emplace_back(CancelRejected{.order = id, .reason = RejectReason::UnknownOrder});
        return;
    }
    const Quantity remaining = orders_[node].remaining;
    remove_order(node);
    out.emplace_back(OrderCanceled{
        .order = id, .canceled_quantity = remaining, .reason = CancelReason::Requested});
}

void PooledMatchingEngine::replace(const ReplaceOrder& request, std::vector<MatchEvent>& out) {
    const std::uint32_t node =
        request.id.is_valid() ? index_.find(request.id) : OrderIndex::kNotFound;
    if (node == OrderIndex::kNotFound) {
        out.emplace_back(
            ReplaceRejected{.order = request.id, .reason = RejectReason::UnknownOrder});
        return;
    }
    OrderNode& order = orders_[node];
    Level& level = levels_[order.level];
    const std::uint32_t book_idx = level.book;
    const Book& book = books_[book_idx];
    if (!is_valid_price(book.spec, request.price)) {
        out.emplace_back(
            ReplaceRejected{.order = request.id, .reason = RejectReason::InvalidPrice});
        return;
    }
    if (!is_valid_order_quantity(book.spec, request.quantity)) {
        out.emplace_back(
            ReplaceRejected{.order = request.id, .reason = RejectReason::InvalidQuantity});
        return;
    }

    const Side side = level.side;
    if (request.price == level.price && request.quantity <= order.remaining) {
        level.total -= order.remaining - request.quantity;
        order.remaining = request.quantity;
        out.emplace_back(OrderReplaced{.order = request.id,
                                       .price = request.price,
                                       .quantity = request.quantity,
                                       .priority_retained = true});
        return;
    }

    // Capacity: a new level is needed at the new price on a full side, and
    // removing this order would not free one (its level keeps other orders,
    // or the new price is the same level).
    const bool frees_level = level.head == level.tail && level.price != request.price;
    if (book.sides[side_index(side)].size() >= config_.max_levels_per_side && !frees_level &&
        !has_level(book, side, request.price)) {
        out.emplace_back(
            ReplaceRejected{.order = request.id, .reason = RejectReason::CapacityExceeded});
        return;
    }

    remove_order(node);
    out.emplace_back(OrderReplaced{.order = request.id,
                                   .price = request.price,
                                   .quantity = request.quantity,
                                   .priority_retained = false});
    const Quantity remaining =
        match(book_idx, request.id, side, request.price, request.quantity, out);
    if (!remaining.is_zero()) {
        rest(book_idx, request.id, side, request.price, remaining);
    }
}

Quantity PooledMatchingEngine::match(std::uint32_t book_idx, OrderId id, Side side,
                                     std::optional<Price> limit, Quantity remaining,
                                     std::vector<MatchEvent>& out) {
    Book& book = books_[book_idx];
    auto& contra = book.sides[side_index(opposite(side))];
    while (!remaining.is_zero() && !contra.empty()) {
        const std::uint32_t level_idx = contra.back().level;
        Level& level = levels_[level_idx];
        if (!crosses(side, limit, level.price)) {
            break;
        }
        while (!remaining.is_zero() && level.head != kNil) {
            const std::uint32_t node = level.head;
            OrderNode& resting = orders_[node];
            const Quantity fill = std::min(remaining, resting.remaining);
            remaining -= fill;
            resting.remaining -= fill;
            level.total -= fill;
            out.emplace_back(TradeExecuted{.trade_id = next_trade_id_++,
                                           .instrument = book.id,
                                           .aggressor = id,
                                           .resting = resting.id,
                                           .aggressor_side = side,
                                           .price = level.price,
                                           .quantity = fill,
                                           .aggressor_remaining = remaining,
                                           .resting_remaining = resting.remaining});
            if (resting.remaining.is_zero()) {
                level.head = resting.next;
                if (level.head != kNil) {
                    orders_[level.head].prev = kNil;
                } else {
                    level.tail = kNil;
                }
                index_.erase(resting.id);
                free_order(node);
            }
        }
        if (level.head == kNil) {
            contra.pop_back();
            free_level(level_idx);
        }
    }
    return remaining;
}

bool PooledMatchingEngine::can_fill(const Book& book, Side side, std::optional<Price> limit,
                                    Quantity quantity) const noexcept {
    const auto& contra = book.sides[side_index(opposite(side))];
    Quantity total = Quantity::zero();
    for (auto it = contra.rbegin(); it != contra.rend(); ++it) {
        const Level& level = levels_[it->level];
        if (!crosses(side, limit, level.price)) {
            break;
        }
        total += level.total;
        if (total >= quantity) {
            return true;
        }
    }
    return false;
}

void PooledMatchingEngine::rest(std::uint32_t book_idx, OrderId id, Side side, Price price,
                                Quantity quantity) {
    auto& refs = books_[book_idx].sides[side_index(side)];
    const std::int64_t key = level_key(side, price);
    const std::size_t pos = lower_bound(refs, key);

    std::uint32_t level_idx = kNil;
    if (pos < refs.size() && refs[pos].key == key) {
        level_idx = refs[pos].level;
    } else {
        level_idx = allocate_level();
        Level& level = levels_[level_idx];
        level = Level{.price = price,
                      .total = Quantity::zero(),
                      .head = kNil,
                      .tail = kNil,
                      .book = book_idx,
                      .side = side};
        refs.insert(refs.begin() + static_cast<std::ptrdiff_t>(pos),
                    LevelRef{.key = key, .level = level_idx});
    }

    const std::uint32_t node = allocate_order();
    Level& level = levels_[level_idx];
    orders_[node] = OrderNode{
        .id = id, .remaining = quantity, .prev = level.tail, .next = kNil, .level = level_idx};
    if (level.tail != kNil) {
        orders_[level.tail].next = node;
    } else {
        level.head = node;
    }
    level.tail = node;
    level.total += quantity;
    index_.insert(id, node);
}

void PooledMatchingEngine::remove_order(std::uint32_t node) {
    OrderNode& order = orders_[node];
    const std::uint32_t level_idx = order.level;
    Level& level = levels_[level_idx];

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
    level.total -= order.remaining;
    index_.erase(order.id);
    free_order(node);

    if (level.head == kNil) {
        auto& refs = books_[level.book].sides[side_index(level.side)];
        const std::size_t pos = lower_bound(refs, level_key(level.side, level.price));
        assert(pos < refs.size() && refs[pos].level == level_idx);
        refs.erase(refs.begin() + static_cast<std::ptrdiff_t>(pos));
        free_level(level_idx);
    }
}

std::optional<BookLevel> PooledMatchingEngine::best_bid(InstrumentId instrument) const {
    const std::uint32_t idx = book_index(instrument);
    if (idx == kNil || books_[idx].sides[0].empty()) {
        return std::nullopt;
    }
    const Level& level = levels_[books_[idx].sides[0].back().level];
    return BookLevel{.price = level.price, .quantity = level.total};
}

std::optional<BookLevel> PooledMatchingEngine::best_ask(InstrumentId instrument) const {
    const std::uint32_t idx = book_index(instrument);
    if (idx == kNil || books_[idx].sides[1].empty()) {
        return std::nullopt;
    }
    const Level& level = levels_[books_[idx].sides[1].back().level];
    return BookLevel{.price = level.price, .quantity = level.total};
}

std::size_t PooledMatchingEngine::depth(InstrumentId instrument, Side side,
                                        std::span<BookLevel> out) const {
    const std::uint32_t idx = book_index(instrument);
    if (idx == kNil) {
        return 0;
    }
    const auto& refs = books_[idx].sides[side_index(side)];
    std::size_t count = 0;
    for (auto it = refs.rbegin(); it != refs.rend() && count < out.size(); ++it, ++count) {
        const Level& level = levels_[it->level];
        out[count] = BookLevel{.price = level.price, .quantity = level.total};
    }
    return count;
}

std::optional<RestingOrderInfo> PooledMatchingEngine::find_order(OrderId id) const {
    if (!id.is_valid()) {
        return std::nullopt;
    }
    const std::uint32_t node = index_.find(id);
    if (node == OrderIndex::kNotFound) {
        return std::nullopt;
    }
    const OrderNode& order = orders_[node];
    const Level& level = levels_[order.level];
    return RestingOrderInfo{.id = id,
                            .instrument = books_[level.book].id,
                            .side = level.side,
                            .price = level.price,
                            .remaining = order.remaining};
}

std::optional<std::string> PooledMatchingEngine::find_invariant_violation() const {
    std::size_t live_orders = 0;
    std::size_t live_levels = 0;

    for (std::uint32_t b = 0; b < books_.size(); ++b) {
        const Book& book = books_[b];
        for (const Side side : {Side::Buy, Side::Sell}) {
            const auto& refs = book.sides[side_index(side)];
            if (refs.size() > config_.max_levels_per_side) {
                return std::format("book {} side exceeds level capacity", b);
            }
            for (std::size_t i = 0; i < refs.size(); ++i) {
                const LevelRef& ref = refs[i];
                if (i > 0 && refs[i - 1].key >= ref.key) {
                    return std::format("book {} levels not strictly sorted", b);
                }
                const Level& level = levels_[ref.level];
                ++live_levels;
                if (level.book != b || level.side != side ||
                    level_key(side, level.price) != ref.key) {
                    return std::format("level {} metadata inconsistent", ref.level);
                }
                if (!is_valid_price(book.spec, level.price)) {
                    return std::format("invalid level price {}", to_string(level.price));
                }
                if (level.head == kNil) {
                    return std::format("empty level at {}", to_string(level.price));
                }
                Quantity sum = Quantity::zero();
                std::uint32_t prev = kNil;
                for (std::uint32_t n = level.head; n != kNil; n = orders_[n].next) {
                    const OrderNode& order = orders_[n];
                    ++live_orders;
                    if (order.prev != prev || order.level != ref.level) {
                        return std::format("order {} links inconsistent", order.id.value());
                    }
                    if (!order.remaining.is_positive()) {
                        return std::format("order {} has non-positive remaining", order.id.value());
                    }
                    if (index_.find(order.id) != n) {
                        return std::format("order {} index entry stale", order.id.value());
                    }
                    sum += order.remaining;
                    prev = n;
                }
                if (level.tail != prev) {
                    return std::format("level {} tail inconsistent", ref.level);
                }
                if (sum != level.total) {
                    return std::format("level {} total {} != sum {}", ref.level,
                                       to_string(level.total), to_string(sum));
                }
            }
        }
        const auto& bids = book.sides[0];
        const auto& asks = book.sides[1];
        if (!bids.empty() && !asks.empty() &&
            levels_[bids.back().level].price >= levels_[asks.back().level].price) {
            return std::format("crossed resting book {}", b);
        }
    }

    if (live_orders != index_.size()) {
        return std::format("index has {} entries but books hold {}", index_.size(), live_orders);
    }
    std::size_t free_orders = 0;
    for (std::uint32_t n = free_order_head_; n != kNil; n = orders_[n].next) {
        if (++free_orders > orders_.size()) {
            return std::string{"order free list has a cycle"};
        }
    }
    std::size_t free_levels = 0;
    for (std::uint32_t l = free_level_head_; l != kNil; l = levels_[l].head) {
        if (++free_levels > levels_.size()) {
            return std::string{"level free list has a cycle"};
        }
    }
    if (free_orders + live_orders != orders_.size()) {
        return std::format("order pool leak: {} free + {} live != {}", free_orders, live_orders,
                           orders_.size());
    }
    if (free_levels + live_levels != levels_.size()) {
        return std::format("level pool leak: {} free + {} live != {}", free_levels, live_levels,
                           levels_.size());
    }
    return std::nullopt;
}

}  // namespace hte
