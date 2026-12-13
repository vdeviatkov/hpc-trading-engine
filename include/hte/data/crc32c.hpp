#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace hte {

/// CRC-32C (Castagnoli, reflected polynomial 0x82F63B78), as used by iSCSI,
/// ext4 and many log formats. Software table implementation: portable and
/// fast enough for recorder rates. `crc` allows incremental computation:
/// crc32c(b, crc32c(a)) == crc32c(a ++ b).
[[nodiscard]] std::uint32_t crc32c(std::span<const std::byte> data, std::uint32_t crc = 0) noexcept;

}  // namespace hte
