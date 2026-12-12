#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "hte/market/instrument.hpp"

namespace hte {

enum class RegistryError : std::uint8_t {
    InvalidSpec,       ///< validate(spec) failed.
    DuplicateSymbol,   ///< (venue, symbol) already registered.
    CapacityExceeded,  ///< InstrumentId space exhausted.
};

[[nodiscard]] std::string_view to_string(RegistryError error) noexcept;

/// Owns instrument reference data and assigns dense InstrumentIds
/// (0, 1, 2, ...), so per-instrument state elsewhere can live in flat arrays
/// indexed by id.
///
/// Intended lifecycle: populated at startup, then read-only. Pointers and
/// references returned by find() are invalidated by add(). Not thread-safe
/// for concurrent add(); concurrent reads after population are safe.
class InstrumentRegistry {
public:
    /// Validates and registers an instrument, returning its new id.
    [[nodiscard]] std::expected<InstrumentId, RegistryError> add(InstrumentSpec spec);

    /// Returns the instrument or nullptr if the id is unknown.
    [[nodiscard]] const Instrument* find(InstrumentId id) const noexcept;

    /// Looks up an instrument by its venue-native symbol.
    [[nodiscard]] std::optional<InstrumentId> find(Venue venue, std::string_view symbol) const;

    [[nodiscard]] std::size_t size() const noexcept { return instruments_.size(); }
    [[nodiscard]] bool empty() const noexcept { return instruments_.empty(); }

    [[nodiscard]] std::span<const Instrument> instruments() const noexcept { return instruments_; }

private:
    struct TransparentStringHash {
        using is_transparent = void;
        [[nodiscard]] std::size_t operator()(std::string_view text) const noexcept {
            return std::hash<std::string_view>{}(text);
        }
    };
    using SymbolIndex =
        std::unordered_map<std::string, InstrumentId, TransparentStringHash, std::equal_to<>>;

    std::vector<Instrument> instruments_;
    std::array<SymbolIndex, kVenueCount> by_symbol_;
};

}  // namespace hte
