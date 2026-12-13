#pragma once

// A deliberately naive matcher used as an independent oracle in randomized
// differential tests. It shares the request/report types with the engine but
// none of its data structures: all resting orders live in one flat vector and
// every lookup is a linear scan. Slow and obviously correct.

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <vector>

#include "hte/market/instrument.hpp"
#include "hte/matching/orders.hpp"
#include "hte/orderbook/book_level.hpp"

namespace hte::test {

class NaiveMatcher {
public:
    void add_instrument(const Instrument& instrument) {
        specs_.emplace(instrument.id.value(), instrument.spec);
    }

    void submit(const NewOrder& order, std::vector<MatchEvent>& out) {
        const auto reject = [&](RejectReason reason) {
            out.emplace_back(OrderRejected{.order = order.id, .reason = reason});
        };
        if (!order.id.is_valid()) {
            return reject(RejectReason::InvalidOrderId);
        }
        if (find(order.id)) {
            return reject(RejectReason::DuplicateOrderId);
        }
        const auto spec_it = specs_.find(order.instrument.value());
        if (spec_it == specs_.end()) {
            return reject(RejectReason::UnknownInstrument);
        }
        const InstrumentSpec& spec = spec_it->second;
        const bool is_market = order.type == OrderType::Market;
        if (is_market && order.time_in_force == TimeInForce::GoodTillCancel) {
            return reject(RejectReason::InvalidTimeInForce);
        }
        if (!is_market && !is_valid_price(spec, order.price)) {
            return reject(RejectReason::InvalidPrice);
        }
        if (!is_valid_order_quantity(spec, order.quantity)) {
            return reject(RejectReason::InvalidQuantity);
        }
        out.emplace_back(OrderAccepted{.order = order.id});

        const std::optional<Price> limit = is_market ? std::nullopt : std::optional{order.price};
        if (order.time_in_force == TimeInForce::FillOrKill) {
            Quantity available = Quantity::zero();
            for (const Resting& r : resting_) {
                if (r.instrument == order.instrument && r.side != order.side &&
                    crosses(order.side, limit, r.price)) {
                    available += r.remaining;
                }
            }
            if (available < order.quantity) {
                out.emplace_back(OrderCanceled{.order = order.id,
                                               .canceled_quantity = order.quantity,
                                               .reason = CancelReason::Expired});
                return;
            }
        }
        const Quantity left =
            match(order.instrument, order.id, order.side, limit, order.quantity, out);
        if (left.is_zero()) {
            return;
        }
        if (order.time_in_force == TimeInForce::GoodTillCancel) {
            resting_.push_back(Resting{order.id, order.instrument, order.side, order.price, left,
                                       next_sequence_++});
        } else {
            out.emplace_back(OrderCanceled{
                .order = order.id, .canceled_quantity = left, .reason = CancelReason::Expired});
        }
    }

    void cancel(OrderId id, std::vector<MatchEvent>& out) {
        const auto index = find(id);
        if (!index) {
            out.emplace_back(CancelRejected{.order = id, .reason = RejectReason::UnknownOrder});
            return;
        }
        const Quantity remaining = resting_[*index].remaining;
        erase(*index);
        out.emplace_back(OrderCanceled{
            .order = id, .canceled_quantity = remaining, .reason = CancelReason::Requested});
    }

    void replace(const ReplaceOrder& request, std::vector<MatchEvent>& out) {
        const auto index = find(request.id);
        if (!index) {
            out.emplace_back(
                ReplaceRejected{.order = request.id, .reason = RejectReason::UnknownOrder});
            return;
        }
        Resting& order = resting_[*index];
        const InstrumentSpec& spec = specs_.at(order.instrument.value());
        if (!is_valid_price(spec, request.price)) {
            out.emplace_back(
                ReplaceRejected{.order = request.id, .reason = RejectReason::InvalidPrice});
            return;
        }
        if (!is_valid_order_quantity(spec, request.quantity)) {
            out.emplace_back(
                ReplaceRejected{.order = request.id, .reason = RejectReason::InvalidQuantity});
            return;
        }
        if (request.price == order.price && request.quantity <= order.remaining) {
            order.remaining = request.quantity;
            out.emplace_back(OrderReplaced{.order = request.id,
                                           .price = request.price,
                                           .quantity = request.quantity,
                                           .priority_retained = true});
            return;
        }
        const Resting copy = order;
        erase(*index);
        out.emplace_back(OrderReplaced{.order = request.id,
                                       .price = request.price,
                                       .quantity = request.quantity,
                                       .priority_retained = false});
        const Quantity left =
            match(copy.instrument, copy.id, copy.side, request.price, request.quantity, out);
        if (!left.is_zero()) {
            resting_.push_back(Resting{copy.id, copy.instrument, copy.side, request.price, left,
                                       next_sequence_++});
        }
    }

    [[nodiscard]] std::size_t resting_order_count() const noexcept { return resting_.size(); }

    [[nodiscard]] std::optional<BookLevel> best(InstrumentId instrument, Side side) const {
        std::optional<Price> best_price;
        for (const Resting& r : resting_) {
            if (r.instrument == instrument && r.side == side &&
                (!best_price ||
                 (side == Side::Buy ? r.price > *best_price : r.price < *best_price))) {
                best_price = r.price;
            }
        }
        if (!best_price) {
            return std::nullopt;
        }
        Quantity total = Quantity::zero();
        for (const Resting& r : resting_) {
            if (r.instrument == instrument && r.side == side && r.price == *best_price) {
                total += r.remaining;
            }
        }
        return BookLevel{.price = *best_price, .quantity = total};
    }

private:
    struct Resting {
        OrderId id;
        InstrumentId instrument;
        Side side;
        Price price;
        Quantity remaining;
        std::uint64_t sequence;  // arrival order for time priority
    };

    static bool crosses(Side side, const std::optional<Price>& limit, Price resting_price) {
        if (!limit) {
            return true;
        }
        return side == Side::Buy ? resting_price <= *limit : resting_price >= *limit;
    }

    std::optional<std::size_t> find(OrderId id) const {
        for (std::size_t i = 0; i < resting_.size(); ++i) {
            if (resting_[i].id == id) {
                return i;
            }
        }
        return std::nullopt;
    }

    void erase(std::size_t index) {
        resting_.erase(resting_.begin() + static_cast<std::ptrdiff_t>(index));
    }

    /// Index of the best opposite order the incoming order may trade with.
    std::optional<std::size_t> best_counterparty(InstrumentId instrument, Side side,
                                                 const std::optional<Price>& limit) const {
        std::optional<std::size_t> best;
        for (std::size_t i = 0; i < resting_.size(); ++i) {
            const Resting& r = resting_[i];
            if (r.instrument != instrument || r.side == side || !crosses(side, limit, r.price)) {
                continue;
            }
            if (!best) {
                best = i;
                continue;
            }
            const Resting& b = resting_[*best];
            const bool better_price = side == Side::Buy ? r.price < b.price : r.price > b.price;
            if (better_price || (r.price == b.price && r.sequence < b.sequence)) {
                best = i;
            }
        }
        return best;
    }

    Quantity match(InstrumentId instrument, OrderId id, Side side,
                   const std::optional<Price>& limit, Quantity remaining,
                   std::vector<MatchEvent>& out) {
        while (!remaining.is_zero()) {
            const auto index = best_counterparty(instrument, side, limit);
            if (!index) {
                break;
            }
            Resting& r = resting_[*index];
            const Quantity fill = remaining < r.remaining ? remaining : r.remaining;
            remaining -= fill;
            r.remaining -= fill;
            out.emplace_back(TradeExecuted{.trade_id = next_trade_id_++,
                                           .instrument = instrument,
                                           .aggressor = id,
                                           .resting = r.id,
                                           .aggressor_side = side,
                                           .price = r.price,
                                           .quantity = fill,
                                           .aggressor_remaining = remaining,
                                           .resting_remaining = r.remaining});
            if (r.remaining.is_zero()) {
                erase(*index);
            }
        }
        return remaining;
    }

    std::map<std::uint32_t, InstrumentSpec> specs_;
    std::vector<Resting> resting_;
    std::uint64_t next_sequence_{0};
    std::uint64_t next_trade_id_{1};
};

}  // namespace hte::test
