#include "hte/events/determinism_probe.hpp"

#include <type_traits>

#include "hte/data/event_codec.hpp"

namespace hte {

DeterminismProbe::DeterminismProbe(std::size_t instrument_count, Duration snapshot_interval)
    : interval_{snapshot_interval} {
    books_.reserve(instrument_count);
    for (std::size_t i = 0; i < instrument_count; ++i) {
        books_.emplace_back(InstrumentId{static_cast<std::uint32_t>(i)});
    }
}

void DeterminismProbe::on_market_event(const MarketEvent& event, EventContext& context) {
    ++events_;
    scratch_.clear();
    encode_market_event(event, scratch_);
    hash_.update(scratch_);
    hash_.update_integer(to_unix_nanos(context.now()));

    const auto index = header_of(event).instrument.value();
    if (index < books_.size()) {
        std::visit(
            [this, index](const auto& e) {
                using T = std::decay_t<decltype(e)>;
                if constexpr (std::is_same_v<T, BookResetEvent> ||
                              std::is_same_v<T, BookLevelUpdate> ||
                              std::is_same_v<T, BookSnapshotEndEvent>) {
                    (void)books_[index].apply(e);
                }
            },
            event);
    }
    if (!timer_started_) {
        timer_started_ = true;
        context.schedule_after(interval_);
    }
}

void DeterminismProbe::on_timer(const TimerEvent& timer, EventContext& context) {
    ++snapshots_;
    hash_.update_integer(timer.timer_id);
    hash_.update_integer(to_unix_nanos(timer.scheduled_time));
    hash_.update_integer(to_unix_nanos(context.now()));
    for (const L2Book& book : books_) {
        hash_.update_integer(static_cast<std::uint8_t>(book.state()));
        hash_.update_integer(book.level_count(Side::Buy));
        hash_.update_integer(book.level_count(Side::Sell));
        const auto bid = book.best_bid();
        const auto ask = book.best_ask();
        hash_.update_integer(bid ? bid->price.raw() : 0);
        hash_.update_integer(bid ? bid->quantity.raw() : 0);
        hash_.update_integer(ask ? ask->price.raw() : 0);
        hash_.update_integer(ask ? ask->quantity.raw() : 0);
    }
    context.schedule_at(timer.scheduled_time + interval_);
}

}  // namespace hte
