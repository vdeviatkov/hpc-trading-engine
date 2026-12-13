#pragma once

#include <cstddef>
#include <expected>
#include <filesystem>
#include <span>
#include <string>

namespace hte {

/// Read-only memory mapping of a whole file (POSIX mmap). Move-only.
class MappedFile {
public:
    enum class Access : unsigned char {
        Sequential,  ///< Hint the kernel to read ahead (MADV_SEQUENTIAL).
        Random,
    };

    [[nodiscard]] static std::expected<MappedFile, std::string> open(
        const std::filesystem::path& path, Access access = Access::Sequential);

    MappedFile(MappedFile&& other) noexcept;
    MappedFile& operator=(MappedFile&& other) noexcept;
    MappedFile(const MappedFile&) = delete;
    MappedFile& operator=(const MappedFile&) = delete;
    ~MappedFile();

    [[nodiscard]] std::span<const std::byte> bytes() const noexcept { return {data_, size_}; }
    [[nodiscard]] std::size_t size() const noexcept { return size_; }

private:
    MappedFile(const std::byte* data, std::size_t size) noexcept : data_{data}, size_{size} {}
    void release() noexcept;

    const std::byte* data_{nullptr};
    std::size_t size_{0};
};

}  // namespace hte
