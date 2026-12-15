#include "hte/matching/reference_matching_engine.hpp"

#include <algorithm>
#include <cassert>
#include <format>
#include <iterator>

#include "hte/core/decimal.hpp"

namespace hte {

std::string_view to_string(OrderType type) noexcept {
    switch (type) {
        case OrderType::Limit:
            return "limit";
        case OrderType::Market:
            return "market";
    }
    return "unknown";
}

std::string_view to_string(TimeInForce tif) noexcept {
    switch (tif) {
        case TimeInForce::GoodTillCancel:
            return "gtc";
        case TimeInForce::ImmediateOrCancel:
            return "ioc";
        case TimeInForce::FillOrKill:
            return "fok";
    }
    return "unknown";
}

std::string_view to_string(RejectReason reason) noexcept {
    switch (reason) {
        case RejectReason::InvalidOrderId:
            return "invalid order id";
        case RejectReason::DuplicateOrderId:
            return "duplicate order id";
        case RejectReason::UnknownInstrument:
            return "unknown instrument";
        case RejectReason::InvalidPrice:
            return "invalid price";
        case RejectReason::InvalidQuantity:
            return "invalid quantity";
        case RejectReason::InvalidTimeInForce:
            return "invalid time in force";
        case RejectReason::UnknownOrder:
            return "unknown order";
        case RejectReason::VenueRejected:
            return "venue rejected";
        case RejectReason::CapacityExceeded:
            return "engine capacity exceeded";
    }
    return "unknown";
}

std::string_view to_string(CancelReason reason) noexcept {
    switch (reason) {
        case CancelReason::Requested:
            return "requested";
        case CancelReason::VenueCanceled:
            return "venue canceled";
        case CancelReason::Expired:
            return "expired";
    }
    return "unknown";
}

namespace {

/// True if an incoming order on `side` with `limit` may trade at `resting_price`.
bool crosses(Side side, std::optional<Price> limit, Price resting_price) noexcept {
    if (!limit) {
        return true;  // market order
    }
    return side == Side::Buy ? resting_price <= *limit : resting_price >= *limit;
}

}  // namespace

std::expected<void, EngineError> ReferenceMatchingEngine::add_instrument(
    const Instrument& instrument) {
    const auto [it, inserted] =
        books_.try_emplace(instrument.id, Book{.spec = instrument.spec, .bids = {}, .asks = {}});
    if (!inserted) {
        return std::unexpected(EngineError::DuplicateInstrument);
    }
    return {};
}

ReferenceMatchingEngine::Book* ReferenceMatchingEngine::find_book(InstrumentId instrument) {
    const auto it = books_.find(instrument);
    return it == books_.end() ? nullptr : &it->second;
}

const ReferenceMatchingEngine::Book* ReferenceMatchingEngine::find_book(
    InstrumentId instrument) const {
    const auto it = books_.find(instrument);
    return it == books_.end() ? nullptr : &it->second;
}

void ReferenceMatchingEngine::submit(const NewOrder& order, std::vector<MatchEvent>& out) {
    const auto reject = [&](RejectReason reason) {
        out.emplace_back(OrderRejected{.order = order.id, .reason = reason});
    };

    if (!order.id.is_valid()) {
        return reject(RejectReason::InvalidOrderId);
    }
    if (index_.contains(order.id)) {
        return reject(RejectReason::DuplicateOrderId);
    }
    Book* book = find_book(order.instrument);
    if (book == nullptr) {
        return reject(RejectReason::UnknownInstrument);
    }
    const bool is_market = order.type == OrderType::Market;
    if (is_market && order.time_in_force == TimeInForce::GoodTillCancel) {
        return reject(RejectReason::InvalidTimeInForce);
    }
    if (!is_market && !is_valid_price(book->spec, order.price)) {
        return reject(RejectReason::InvalidPrice);
    }
    if (!is_valid_order_quantity(book->spec, order.quantity)) {
        return reject(RejectReason::InvalidQuantity);
    }

    out.emplace_back(OrderAccepted{.order = order.id});

    const std::optional<Price> limit = is_market ? std::nullopt : std::optional{order.price};

    if (order.time_in_force == TimeInForce::FillOrKill &&
        !can_fill(*book, order.side, limit, order.quantity)) {
        out.emplace_back(OrderCanceled{.order = order.id,
                                       .canceled_quantity = order.quantity,
                                       .reason = CancelReason::Expired});
        return;
    }

    const Quantity remaining =
        match(*book, order.instrument, order.id, order.side, limit, order.quantity, out);
    if (remaining.is_zero()) {
        return;
    }
    if (order.time_in_force == TimeInForce::GoodTillCancel) {
        rest(*book, order.instrument, order.id, order.side, order.price, remaining);
    } else {
        out.emplace_back(OrderCanceled{
            .order = order.id, .canceled_quantity = remaining, .reason = CancelReason::Expired});
    }
}

void ReferenceMatchingEngine::cancel(OrderId id, std::vector<MatchEvent>& out) {
    const auto it = index_.find(id);
    if (it == index_.end()) {
        out.emplace_back(CancelRejected{.order = id, .reason = RejectReason::UnknownOrder});
        return;
    }
    const Locator locator = it->second;
    const Quantity remaining = locator.position->remaining;
    remove_resting(books_.at(locator.instrument), locator);
    out.emplace_back(OrderCanceled{
        .order = id, .canceled_quantity = remaining, .reason = CancelReason::Requested});
}

void ReferenceMatchingEngine::replace(const ReplaceOrder& request, std::vector<MatchEvent>& out) {
    const auto it = index_.find(request.id);
    if (it == index_.end()) {
        out.emplace_back(
            ReplaceRejected{.order = request.id, .reason = RejectReason::UnknownOrder});
        return;
    }
    Locator locator = it->second;
    Book& book = books_.at(locator.instrument);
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

    Order& order = *locator.position;
    if (request.price == locator.price && request.quantity <= order.remaining) {
        // Same price, not increasing: amend in place, keep time priority.
        order.remaining = request.quantity;
        out.emplace_back(OrderReplaced{.order = request.id,
                                       .price = request.price,
                                       .quantity = request.quantity,
                                       .priority_retained = true});
        return;
    }

    // Lose priority: remove, then re-enter as a new aggressor with the same id.
    const Side side = locator.side;
    remove_resting(book, locator);
    out.emplace_back(OrderReplaced{.order = request.id,
                                   .price = request.price,
                                   .quantity = request.quantity,
                                   .priority_retained = false});
    const Quantity remaining =
        match(book, locator.instrument, request.id, side, request.price, request.quantity, out);
    if (!remaining.is_zero()) {
        rest(book, locator.instrument, request.id, side, request.price, remaining);
    }
}

Quantity ReferenceMatchingEngine::match(Book& book, InstrumentId instrument, OrderId id, Side side,
                                        std::optional<Price> limit, Quantity remaining,
                                        std::vector<MatchEvent>& out) {
    const auto sweep = [&](auto& opposite) {
        while (!remaining.is_zero() && !opposite.empty()) {
            auto level_it = opposite.begin();
            const Price level_price = level_it->first;
            if (!crosses(side, limit, level_price)) {
                break;
            }
            Level& level = level_it->second;
            while (!remaining.is_zero() && !level.empty()) {
                Order& resting = level.front();
                const Quantity fill = std::min(remaining, resting.remaining);
                remaining -= fill;
                resting.remaining -= fill;
                out.emplace_back(TradeExecuted{.trade_id = next_trade_id_++,
                                               .instrument = instrument,
                                               .aggressor = id,
                                               .resting = resting.id,
                                               .aggressor_side = side,
                                               .price = level_price,
                                               .quantity = fill,
                                               .aggressor_remaining = remaining,
                                               .resting_remaining = resting.remaining});
                if (resting.remaining.is_zero()) {
                    index_.erase(resting.id);
                    level.pop_front();
                }
            }
            if (level.empty()) {
                opposite.erase(level_it);
            }
        }
    };
    if (side == Side::Buy) {
        sweep(book.asks);
    } else {
        sweep(book.bids);
    }
    return remaining;
}

bool ReferenceMatchingEngine::can_fill(const Book& book, Side side, std::optional<Price> limit,
                                       Quantity quantity) {
    const auto available = [&](const auto& opposite) {
        Quantity total = Quantity::zero();
        for (const auto& [price, level] : opposite) {
            if (!crosses(side, limit, price)) {
                break;
            }
            for (const Order& order : level) {
                total += order.remaining;
                if (total >= quantity) {
                    return true;
                }
            }
        }
        return false;
    };
    return side == Side::Buy ? available(book.asks) : available(book.bids);
}

void ReferenceMatchingEngine::rest(Book& book, InstrumentId instrument, OrderId id, Side side,
                                   Price price, Quantity quantity) {
    const auto append = [&](auto& levels) {
        Level& level = levels[price];
        level.push_back(Order{.id = id, .remaining = quantity});
        return std::prev(level.end());
    };
    const Level::iterator position = side == Side::Buy ? append(book.bids) : append(book.asks);
    index_.insert_or_assign(
        id, Locator{.instrument = instrument, .side = side, .price = price, .position = position});
}

void ReferenceMatchingEngine::remove_resting(Book& book, const Locator& locator) {
    const auto erase = [&](auto& levels) {
        const auto level_it = levels.find(locator.price);
        assert(level_it != levels.end());
        level_it->second.erase(locator.position);
        if (level_it->second.empty()) {
            levels.erase(level_it);
        }
    };
    const OrderId id = locator.position->id;
    if (locator.side == Side::Buy) {
        erase(book.bids);
    } else {
        erase(book.asks);
    }
    index_.erase(id);
}

std::optional<BookLevel> ReferenceMatchingEngine::best_bid(InstrumentId instrument) const {
    const Book* book = find_book(instrument);
    if (book == nullptr || book->bids.empty()) {
        return std::nullopt;
    }
    Quantity total = Quantity::zero();
    for (const Order& order : book->bids.begin()->second) {
        total += order.remaining;
    }
    return BookLevel{.price = book->bids.begin()->first, .quantity = total};
}

std::optional<BookLevel> ReferenceMatchingEngine::best_ask(InstrumentId instrument) const {
    const Book* book = find_book(instrument);
    if (book == nullptr || book->asks.empty()) {
        return std::nullopt;
    }
    Quantity total = Quantity::zero();
    for (const Order& order : book->asks.begin()->second) {
        total += order.remaining;
    }
    return BookLevel{.price = book->asks.begin()->first, .quantity = total};
}

std::size_t ReferenceMatchingEngine::depth(InstrumentId instrument, Side side,
                                           std::span<BookLevel> out) const {
    const Book* book = find_book(instrument);
    if (book == nullptr) {
        return 0;
    }
    const auto copy = [&out](const auto& levels) {
        std::size_t count = 0;
        for (auto it = levels.begin(); it != levels.end() && count < out.size(); ++it, ++count) {
            Quantity total = Quantity::zero();
            for (const Order& order : it->second) {
                total += order.remaining;
            }
            out[count] = BookLevel{.price = it->first, .quantity = total};
        }
        return count;
    };
    return side == Side::Buy ? copy(book->bids) : copy(book->asks);
}

std::optional<RestingOrderInfo> ReferenceMatchingEngine::find_order(OrderId id) const {
    const auto it = index_.find(id);
    if (it == index_.end()) {
        return std::nullopt;
    }
    const Locator& locator = it->second;
    return RestingOrderInfo{.id = id,
                            .instrument = locator.instrument,
                            .side = locator.side,
                            .price = locator.price,
                            .remaining = locator.position->remaining};
}

std::optional<std::string> ReferenceMatchingEngine::find_invariant_violation() const {
    std::size_t resting_orders = 0;

    const auto check_side = [&](InstrumentId instrument, const Book& book, Side side,
                                const auto& levels) -> std::optional<std::string> {
        for (const auto& [price, level] : levels) {
            if (level.empty()) {
                return std::format("empty level at {}", to_string(price));
            }
            if (!is_valid_price(book.spec, price)) {
                return std::format("invalid level price {}", to_string(price));
            }
            for (auto pos = level.begin(); pos != level.end(); ++pos) {
                ++resting_orders;
                if (!pos->remaining.is_positive()) {
                    return std::format("order {} has non-positive remaining", pos->id.value());
                }
                const auto idx = index_.find(pos->id);
                if (idx == index_.end()) {
                    return std::format("order {} missing from index", pos->id.value());
                }
                const Locator& loc = idx->second;
                if (loc.instrument != instrument || loc.side != side || loc.price != price ||
                    loc.position != Level::const_iterator{pos}) {
                    return std::format("index entry of order {} is stale", pos->id.value());
                }
            }
        }
        return std::nullopt;
    };

    for (const auto& [instrument, book] : books_) {
        if (!book.bids.empty() && !book.asks.empty() &&
            book.bids.begin()->first >= book.asks.begin()->first) {
            return std::format("crossed resting book for instrument {}", instrument.value());
        }
        if (auto violation = check_side(instrument, book, Side::Buy, book.bids)) {
            return violation;
        }
        if (auto violation = check_side(instrument, book, Side::Sell, book.asks)) {
            return violation;
        }
    }
    if (resting_orders != index_.size()) {
        return std::format("index has {} entries but books hold {} orders", index_.size(),
                           resting_orders);
    }
    return std::nullopt;
}

}  // namespace hte
