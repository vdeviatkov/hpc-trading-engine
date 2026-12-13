#include "hte/oms/simulated_gateway.hpp"

#include <utility>

namespace hte::oms {
void SimulatedGateway::submit(GatewayKey, ClientOrderId id, const OrderIntent& intent) {
    requests_.push_back({id, Submit{intent}});
}
void SimulatedGateway::cancel(GatewayKey, ClientOrderId id) {
    requests_.push_back({id, Cancel{}});
}
void SimulatedGateway::replace(GatewayKey, ClientOrderId id, Price price, Quantity leaves,
                               Quantity expected_filled) {
    requests_.push_back({id, Replace{price, leaves, expected_filled}});
}
void SimulatedGateway::request_status(GatewayKey, ClientOrderId id, std::uint64_t after,
                                      std::uint64_t query_id) {
    requests_.push_back({id, Query{after, query_id}});
}

void SimulatedGateway::publish(ReportBody body, Delivery delivery) {
    const auto now = clock_.now();
    history_.push_back({body, now, now});
    if (delivery != Delivery::Lost) {
        emit(history_.back());
        if (delivery == Delivery::Duplicate) {
            emit(history_.back());
        }
    }
}

std::expected<void, SimulationError> SimulatedGateway::process_next(RequestOutcome outcome,
                                                                    Delivery delivery) {
    if (requests_.empty()) {
        return std::unexpected(SimulationError::NoRequest);
    }
    const auto [id, body] = requests_.front();
    requests_.pop_front();
    if (outcome == RequestOutcome::Lost) {
        return {};
    }
    const auto seq = history_.size() + 1;
    const auto it = orders_.find(id);
    const bool reject = outcome == RequestOutcome::Reject;
    if (const auto* submit_request = std::get_if<Submit>(&body)) {
        if (reject || it != orders_.end()) {
            publish(ReportReject{id, seq,
                                 reject ? RejectReason::CapacityExceeded
                                        : RejectReason::DuplicateOrderId},
                    delivery);
        } else {
            const auto& intent = submit_request->intent;
            orders_.emplace(id, WorkingOrder{intent, {}, intent.quantity});
            publish(ReportAck{id, seq, id.value()}, delivery);
        }
    } else if (const auto* query = std::get_if<Query>(&body)) {
        if (reject) {
            return {};
        }
        // Recover executions in original portfolio order across ALL instruments.
        // A status snapshot by itself cannot recover trade prices or fees.
        if (delivery != Delivery::Lost) {
            for (auto i = query->after; i < history_.size(); ++i) {
                auto replay = history_[i];
                replay.receive_time = clock_.now();
                emit(replay);
            }
        }
        if (it == orders_.end()) {
            publish(ReportStatus{id, seq, VenueOrderStatus::NotFound, {}, {}, {}, query->query_id},
                    delivery);
        } else {
            const auto& order = it->second;
            publish(ReportStatus{id, seq,
                                 order.leaves.is_zero() ? VenueOrderStatus::Done
                                                        : VenueOrderStatus::Working,
                                 order.filled, order.leaves, order.intent.price, query->query_id},
                    delivery);
        }
    } else {
        const bool gone = it == orders_.end() || it->second.leaves.is_zero();
        const auto reason = gone ? RejectReason::UnknownOrder : RejectReason::CapacityExceeded;
        if (const auto* change = std::get_if<Replace>(&body)) {
            // Compare-and-set prevents spending both the old and new reservation.
            if (gone || reject || it->second.filled != change->expected_filled) {
                publish(
                    ReportReplaceReject{id, seq,
                                        gone || reject ? reason : RejectReason::InvalidQuantity},
                    delivery);
            } else {
                it->second.intent.price = change->price;
                it->second.leaves = change->leaves;
                publish(ReportReplaced{id, seq, change->price, change->leaves}, delivery);
            }
        } else if (gone || reject) {
            publish(ReportCancelReject{id, seq, reason}, delivery);
        } else {
            const auto leaves = std::exchange(it->second.leaves, Quantity{});
            publish(ReportCanceled{id, seq, leaves, CancelReason::Requested}, delivery);
        }
    }
    return {};
}

std::expected<void, SimulationError> SimulatedGateway::fill(ClientOrderId id, Price price,
                                                            Quantity quantity, Amount fee,
                                                            Delivery delivery,
                                                            Liquidity liquidity) {
    const auto it = orders_.find(id);
    if (it == orders_.end() || it->second.leaves.is_zero()) {
        return std::unexpected(SimulationError::NotWorking);
    }
    auto& order = it->second;
    const auto& intent = order.intent;
    const auto& spec = registry_.find(intent.instrument)->spec;
    if (!is_valid_price(spec, price) || !quantity.is_positive() ||
        !is_multiple_of(quantity, spec.lot_size) || quantity > order.leaves || fee.is_negative() ||
        fee.raw() >
            static_cast<int128_t>(fee_limit_.raw()) * (quantity.raw() / spec.lot_size.raw()) ||
        (intent.side == Side::Buy ? price > intent.price : price < intent.price)) {
        return std::unexpected(SimulationError::InvalidFill);
    }
    order.leaves -= quantity;
    order.filled += quantity;
    publish(ReportFill{id, history_.size() + 1, price, quantity, fee, liquidity}, delivery);
    return {};
}

std::expected<void, SimulationError> SimulatedGateway::expire(ClientOrderId id, Delivery delivery) {
    const auto it = orders_.find(id);
    if (it == orders_.end() || it->second.leaves.is_zero()) {
        return std::unexpected(SimulationError::NotWorking);
    }
    const auto leaves = std::exchange(it->second.leaves, Quantity{});
    publish(ReportCanceled{id, history_.size() + 1, leaves, CancelReason::Expired}, delivery);
    return {};
}
}  // namespace hte::oms
