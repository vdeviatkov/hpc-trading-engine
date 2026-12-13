#include "hte/orderbook/l2_book.hpp"

#include <algorithm>

namespace hte {

std::string_view to_string(BookState state) noexcept {
    switch (state) {
        case BookState::AwaitingSnapshot:
            return "awaiting_snapshot";
        case BookState::Snapshotting:
            return "snapshotting";
        case BookState::Valid:
            return "valid";
        case BookState::Invalid:
            return "invalid";
    }
    return "unknown";
}

std::string_view to_string(L2BookError error) noexcept {
    switch (error) {
        case L2BookError::WrongInstrument:
            return "event for a different instrument";
        case L2BookError::NonPositivePrice:
            return "price must be positive";
        case L2BookError::NegativeQuantity:
            return "quantity must not be negative";
        case L2BookError::UnexpectedSnapshot:
            return "snapshot data outside a snapshot";
        case L2BookError::UnexpectedDelta:
            return "delta while book is not valid";
    }
    return "unknown";
}

bool L2Book::is_crossed() const noexcept {
    return !bids_.empty() && !asks_.empty() && bids_.begin()->first >= asks_.begin()->first;
}

std::optional<BookLevel> L2Book::best_bid() const noexcept {
    if (bids_.empty()) {
        return std::nullopt;
    }
    return BookLevel{.price = bids_.begin()->first, .quantity = bids_.begin()->second};
}

std::optional<BookLevel> L2Book::best_ask() const noexcept {
    if (asks_.empty()) {
        return std::nullopt;
    }
    return BookLevel{.price = asks_.begin()->first, .quantity = asks_.begin()->second};
}

Quantity L2Book::quantity_at(Side side, Price price) const noexcept {
    if (side == Side::Buy) {
        const auto it = bids_.find(price);
        return it == bids_.end() ? Quantity::zero() : it->second;
    }
    const auto it = asks_.find(price);
    return it == asks_.end() ? Quantity::zero() : it->second;
}

std::size_t L2Book::level_count(Side side) const noexcept {
    return side == Side::Buy ? bids_.size() : asks_.size();
}

std::size_t L2Book::depth(Side side, std::span<BookLevel> out) const noexcept {
    const auto copy = [&out](const auto& levels) {
        std::size_t count = 0;
        for (auto it = levels.begin(); it != levels.end() && count < out.size(); ++it, ++count) {
            out[count] = BookLevel{.price = it->first, .quantity = it->second};
        }
        return count;
    };
    return side == Side::Buy ? copy(bids_) : copy(asks_);
}

std::expected<void, L2BookError> L2Book::apply(const BookResetEvent& event) {
    if (event.header.instrument != instrument_) {
        return fail(L2BookError::WrongInstrument);
    }
    clear();
    state_ = BookState::Snapshotting;
    last_receive_time_ = event.header.receive_time;
    return {};
}

std::expected<void, L2BookError> L2Book::apply(const BookLevelUpdate& event) {
    if (event.header.instrument != instrument_) {
        return fail(L2BookError::WrongInstrument);
    }
    if (!event.price.is_positive()) {
        return fail(L2BookError::NonPositivePrice);
    }
    if (event.quantity.is_negative()) {
        return fail(L2BookError::NegativeQuantity);
    }
    switch (event.kind) {
        case BookUpdateKind::Snapshot:
            if (state_ != BookState::Snapshotting) {
                return fail(L2BookError::UnexpectedSnapshot);
            }
            break;
        case BookUpdateKind::Delta:
            if (state_ != BookState::Valid) {
                return fail(L2BookError::UnexpectedDelta);
            }
            break;
    }
    set_level(event.side, event.price, event.quantity);
    last_receive_time_ = event.header.receive_time;
    return {};
}

std::expected<void, L2BookError> L2Book::apply(const BookSnapshotEndEvent& event) {
    if (event.header.instrument != instrument_) {
        return fail(L2BookError::WrongInstrument);
    }
    if (state_ != BookState::Snapshotting) {
        return fail(L2BookError::UnexpectedSnapshot);
    }
    state_ = BookState::Valid;
    last_receive_time_ = event.header.receive_time;
    return {};
}

std::expected<void, L2BookError> L2Book::fail(L2BookError error) noexcept {
    state_ = BookState::Invalid;
    return std::unexpected(error);
}

void L2Book::set_level(Side side, Price price, Quantity quantity) {
    const auto update = [&](auto& levels) {
        if (quantity.is_zero()) {
            levels.erase(price);  // removing an absent level is a no-op
        } else {
            levels.insert_or_assign(price, quantity);
        }
    };
    if (side == Side::Buy) {
        update(bids_);
    } else {
        update(asks_);
    }
}

void L2Book::clear() noexcept {
    bids_.clear();
    asks_.clear();
}

}  // namespace hte
