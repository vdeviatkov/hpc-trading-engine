#include "hte/data/mapped_file.hpp"

#include <cerrno>
#include <cstring>
#include <utility>

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace hte {

std::expected<MappedFile, std::string> MappedFile::open(const std::filesystem::path& path,
                                                        Access access) {
    const int fd = ::open(path.c_str(), O_RDONLY);
    if (fd < 0) {
        return std::unexpected("cannot open " + path.string() + ": " + std::strerror(errno));
    }
    struct stat info{};
    if (::fstat(fd, &info) != 0) {
        const std::string error = std::strerror(errno);
        ::close(fd);
        return std::unexpected("cannot stat " + path.string() + ": " + error);
    }
    const auto size = static_cast<std::size_t>(info.st_size);
    if (size == 0) {
        ::close(fd);
        return MappedFile{nullptr, 0};
    }
    void* data = ::mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
    ::close(fd);  // the mapping keeps the file referenced
    if (data == MAP_FAILED) {
        return std::unexpected("cannot mmap " + path.string() + ": " + std::strerror(errno));
    }
    ::madvise(data, size, access == Access::Sequential ? MADV_SEQUENTIAL : MADV_RANDOM);
    return MappedFile{static_cast<const std::byte*>(data), size};
}

MappedFile::MappedFile(MappedFile&& other) noexcept
    : data_{std::exchange(other.data_, nullptr)}, size_{std::exchange(other.size_, 0)} {}

MappedFile& MappedFile::operator=(MappedFile&& other) noexcept {
    if (this != &other) {
        release();
        data_ = std::exchange(other.data_, nullptr);
        size_ = std::exchange(other.size_, 0);
    }
    return *this;
}

MappedFile::~MappedFile() {
    release();
}

void MappedFile::release() noexcept {
    if (data_ != nullptr) {
        ::munmap(const_cast<std::byte*>(data_), size_);
        data_ = nullptr;
        size_ = 0;
    }
}

}  // namespace hte
