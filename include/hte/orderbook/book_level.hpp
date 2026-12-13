#pragma once

#include "hte/core/fixed_point.hpp"

namespace hte {

/// Aggregated quantity resting at one price on one side of a book.
struct BookLevel {
    Price price;
    Quantity quantity;

    friend constexpr bool operator==(const BookLevel&, const BookLevel&) noexcept = default;
};

}  // namespace hte
