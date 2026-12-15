#include "hte/data/log_event_source.hpp"

#include <algorithm>

#include "hte/data/event_codec.hpp"

namespace hte {

LogEventSource::LogEventSource(std::vector<std::filesystem::path> files)
    : files_{std::move(files)} {}

void LogEventSource::remember(const Instrument& instrument) {
    const auto known = std::ranges::find(instruments_, instrument.id, &Instrument::id);
    if (known == instruments_.end()) {
        instruments_.push_back(instrument);
    } else if (known->spec != instrument.spec) {
        error_ = "conflicting instrument definitions";
    }
}

bool LogEventSource::open_next_file() {
    reader_.reset();
    while (next_file_ < files_.size()) {
        const auto& path = files_[next_file_++];
        auto reader = EventLogReader::open(path);
        if (!reader) {
            error_ = reader.error();
            return false;
        }
        reader_.emplace(std::move(*reader));
        return true;
    }
    return false;
}

std::optional<TimedEvent> LogEventSource::next() {
    while (!error_) {
        if (!reader_ && !open_next_file()) {
            return std::nullopt;
        }
        LogRecord record;
        const LogReadStatus status = reader_->next(record);
        if (status == LogReadStatus::End) {
            reader_.reset();
            continue;
        }
        if (status == LogReadStatus::TruncatedTail) {
            ++truncated_files_;
            reader_.reset();
            continue;
        }
        if (status == LogReadStatus::Corrupt) {
            error_ = "corrupt record in " + files_[next_file_ - 1].string() + " at byte " +
                     std::to_string(reader_->offset());
            return std::nullopt;
        }
        if (record.type == RecordType::Instrument) {
            const auto instrument = decode_instrument(record.payload);
            if (!instrument || !instrument->id.is_valid() || !validate(instrument->spec)) {
                error_ = "invalid instrument definition";
                return std::nullopt;
            }
            remember(*instrument);
            continue;
        }
        if (record.type != RecordType::NormalizedEvent) {
            continue;
        }
        auto event = decode_market_event(record.payload);
        if (!event) {
            error_ = "undecodable event in " + files_[next_file_ - 1].string() + ": " +
                     std::string{to_string(event.error())};
            return std::nullopt;
        }
        return TimedEvent{.time = record.receive_time, .event = *event};
    }
    return std::nullopt;
}

std::vector<Instrument> LogEventSource::read_instruments(
    const std::vector<std::filesystem::path>& files) {
    std::vector<Instrument> result;
    for (const auto& path : files) {
        auto reader = EventLogReader::open(path);
        if (!reader) {
            continue;
        }
        LogRecord record;
        while (reader->next(record) == LogReadStatus::Ok) {
            if (record.type == RecordType::Instrument) {
                if (const auto instrument = decode_instrument(record.payload);
                    instrument && std::ranges::none_of(result, [&](const Instrument& i) {
                        return i.id == instrument->id;
                    })) {
                    result.push_back(*instrument);
                }
            } else if (record.type == RecordType::RawMessage ||
                       record.type == RecordType::NormalizedEvent) {
                break;  // instrument records precede market data in each file
            }
        }
    }
    return result;
}

std::vector<std::filesystem::path> expand_log_paths(
    const std::vector<std::filesystem::path>& paths) {
    std::vector<std::filesystem::path> files;
    for (const auto& path : paths) {
        std::error_code ec;
        if (std::filesystem::is_directory(path, ec)) {
            std::vector<std::filesystem::path> found;
            for (const auto& entry : std::filesystem::directory_iterator(path, ec)) {
                if (entry.path().extension() == ".hlog") {
                    found.push_back(entry.path());
                }
            }
            std::ranges::sort(found);
            files.insert(files.end(), found.begin(), found.end());
        } else {
            files.push_back(path);
        }
    }
    return files;
}

}  // namespace hte
