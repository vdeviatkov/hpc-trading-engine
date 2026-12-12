#pragma once

#include <compare>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>

namespace hte {

/// Strongly typed identifier. Distinct tags produce distinct, non-convertible
/// types, so an InstrumentId can never be passed where an OrderId is expected.
///
/// A default-constructed id is *invalid* (all bits set). This makes
/// uninitialized ids detectable rather than silently aliasing id 0.
template <typename Tag, std::unsigned_integral Rep>
class StrongId {
public:
    using rep_type = Rep;
    static constexpr Rep kInvalidValue = std::numeric_limits<Rep>::max();

    constexpr StrongId() noexcept = default;
    constexpr explicit StrongId(Rep value) noexcept : value_{value} {}

    [[nodiscard]] static constexpr StrongId invalid() noexcept { return StrongId{}; }

    [[nodiscard]] constexpr Rep value() const noexcept { return value_; }
    [[nodiscard]] constexpr bool is_valid() const noexcept { return value_ != kInvalidValue; }

    friend constexpr auto operator<=>(StrongId, StrongId) noexcept = default;

private:
    Rep value_{kInvalidValue};
};

struct InstrumentIdTag;
struct OrderIdTag;

/// Dense, engine-assigned instrument identifier (index into the registry).
using InstrumentId = StrongId<InstrumentIdTag, std::uint32_t>;

/// Engine-assigned order identifier, unique within an engine session.
/// Venue order ids (UUID strings at Alpaca and Coinbase) are kept separately.
using OrderId = StrongId<OrderIdTag, std::uint64_t>;

}  // namespace hte

template <typename Tag, typename Rep>
struct std::hash<hte::StrongId<Tag, Rep>> {
    [[nodiscard]] std::size_t operator()(hte::StrongId<Tag, Rep> id) const noexcept {
        return std::hash<Rep>{}(id.value());
    }
};
