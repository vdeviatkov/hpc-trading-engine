#include "hte/market/instrument_registry.hpp"

#include <utility>

namespace hte {

std::string_view to_string(RegistryError error) noexcept {
    switch (error) {
        case RegistryError::InvalidSpec:
            return "invalid instrument specification";
        case RegistryError::DuplicateSymbol:
            return "duplicate symbol for venue";
        case RegistryError::CapacityExceeded:
            return "instrument id space exhausted";
    }
    return "unknown";
}

std::expected<InstrumentId, RegistryError> InstrumentRegistry::add(InstrumentSpec spec) {
    if (!validate(spec)) {
        return std::unexpected(RegistryError::InvalidSpec);
    }
    if (instruments_.size() >= InstrumentId::kInvalidValue) {
        return std::unexpected(RegistryError::CapacityExceeded);
    }

    auto& index = by_symbol_[static_cast<std::size_t>(spec.venue)];
    if (index.contains(spec.symbol)) {
        return std::unexpected(RegistryError::DuplicateSymbol);
    }

    const InstrumentId id{static_cast<InstrumentId::rep_type>(instruments_.size())};
    index.emplace(spec.symbol, id);
    instruments_.push_back(Instrument{.id = id, .spec = std::move(spec)});
    return id;
}

const Instrument* InstrumentRegistry::find(InstrumentId id) const noexcept {
    if (!id.is_valid() || id.value() >= instruments_.size()) {
        return nullptr;
    }
    return &instruments_[id.value()];
}

std::optional<InstrumentId> InstrumentRegistry::find(Venue venue, std::string_view symbol) const {
    const auto venue_index = static_cast<std::size_t>(venue);
    if (venue_index >= by_symbol_.size()) {
        return std::nullopt;
    }
    const auto& index = by_symbol_[venue_index];
    if (const auto it = index.find(symbol); it != index.end()) {
        return it->second;
    }
    return std::nullopt;
}

}  // namespace hte
