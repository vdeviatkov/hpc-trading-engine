#include "hte/adapters/coinbase/coinbase_log_source.hpp"

#include "hte/data/event_codec.hpp"

namespace hte::coinbase {

RawLogEventSource::RawLogEventSource(std::vector<std::filesystem::path> files)
    : files_{std::move(files)} {}

RawLogEventSource::~RawLogEventSource() = default;

const FeedHandlerStats* RawLogEventSource::feed_stats() const noexcept {
    return handler_ ? &handler_->stats() : nullptr;
}

bool RawLogEventSource::open_next_file() {
    reader_.reset();
    if (next_file_ >= files_.size()) {
        return false;
    }
    auto reader = EventLogReader::open(files_[next_file_++]);
    if (!reader) {
        error_ = reader.error();
        return false;
    }
    reader_.emplace(std::move(*reader));
    return true;
}

bool RawLogEventSource::pump() {
    while (pending_.empty() && !error_) {
        if (!reader_ && !open_next_file()) {
            return false;
        }
        LogRecord record;
        const LogReadStatus status = reader_->next(record);
        if (status == LogReadStatus::End || status == LogReadStatus::TruncatedTail) {
            truncated_ = truncated_ || status == LogReadStatus::TruncatedTail;
            reader_.reset();
            continue;
        }
        if (status == LogReadStatus::Corrupt) {
            error_ = "corrupt record in " + files_[next_file_ - 1].string();
            return false;
        }
        switch (record.type) {
            case RecordType::Instrument: {
                const auto instrument = decode_instrument(record.payload);
                if (!instrument) {
                    error_ = "undecodable instrument record";
                    return false;
                }
                const auto existing =
                    registry_.find(instrument->spec.venue, instrument->spec.symbol);
                if (existing) {
                    if (*existing != instrument->id) {
                        error_ =
                            "instrument id changed between files for " + instrument->spec.symbol;
                        return false;
                    }
                } else if (handler_) {
                    error_ = "new instrument after replay started: " + instrument->spec.symbol;
                    return false;
                } else {
                    const auto id = registry_.add(instrument->spec);
                    if (!id || *id != instrument->id) {
                        error_ = "cannot reproduce instrument id for " + instrument->spec.symbol;
                        return false;
                    }
                }
                break;
            }
            case RecordType::Annotation: {
                const auto annotation = decode_annotation(record.payload);
                if (annotation && (annotation->kind == AnnotationKind::Connected ||
                                   annotation->kind == AnnotationKind::Disconnected)) {
                    if (!handler_) {
                        break;  // nothing synchronized yet
                    }
                    handler_->on_connection_reset(record.receive_time);
                }
                break;
            }
            case RecordType::RawMessage: {
                if (!handler_) {
                    handler_ =
                        std::make_unique<FeedHandler>(registry_, [this](const MarketEvent& e) {
                            pending_.push_back(
                                TimedEvent{.time = header_of(e).receive_time, .event = e});
                        });
                }
                const std::string_view text{reinterpret_cast<const char*>(record.payload.data()),
                                            record.payload.size()};
                (void)handler_->on_message(text, record.receive_time);
                break;
            }
            default:
                break;
        }
    }
    return !pending_.empty();
}

std::optional<TimedEvent> RawLogEventSource::next() {
    if (!pump()) {
        return std::nullopt;
    }
    TimedEvent event = pending_.front();
    pending_.pop_front();
    return event;
}

}  // namespace hte::coinbase
