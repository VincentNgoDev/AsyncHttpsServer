#pragma once

#include <cstddef>
#include <cstdint>
#include <ctime>
#include <string>
#include <unordered_map>

#if defined(_WIN32)
inline std::tm* gmtime_r(const std::time_t* value, std::tm* output) {
    return gmtime_s(output, value) == 0 ? output : nullptr;
}
#endif

namespace fs {

struct HostFileData {
    std::string bytes;
    bool directory = false;
    bool failFirstRead = false;
    bool firstReadAttempted = false;
    std::time_t lastWrite = 0;
};

class File {
public:
    File() : data_(nullptr), offset_(0) {}
    explicit File(HostFileData* data) : data_(data), offset_(0) {}
    explicit operator bool() const { return data_ != nullptr; }
    bool isDirectory() const { return data_ != nullptr && data_->directory; }
    std::size_t size() const { return data_ == nullptr ? 0 : data_->bytes.size(); }
    std::time_t getLastWrite() const { return data_ == nullptr ? 0 : data_->lastWrite; }
    bool seek(std::size_t offset) {
        if (data_ == nullptr || offset > data_->bytes.size()) return false;
        offset_ = offset;
        data_->firstReadAttempted = true;
        return true;
    }
    std::size_t read(std::uint8_t* output, std::size_t bytes) {
        if (data_ == nullptr || output == nullptr || data_->directory) return 0;
        if (data_->failFirstRead && !data_->firstReadAttempted) {
            data_->firstReadAttempted = true;
            return 0;
        }
        data_->firstReadAttempted = true;
        const std::size_t remaining = data_->bytes.size() - offset_;
        const std::size_t count = bytes < remaining ? bytes : remaining;
        for (std::size_t i = 0; i < count; ++i)
            output[i] = static_cast<std::uint8_t>(data_->bytes[offset_ + i]);
        offset_ += count;
        return count;
    }
    void close() { data_ = nullptr; offset_ = 0; }

private:
    HostFileData* data_;
    std::size_t offset_;
};

class FS {
public:
    void addFile(const std::string& path, const std::string& bytes,
                 bool failFirstRead = false) {
        HostFileData data;
        data.bytes = bytes;
        data.failFirstRead = failFirstRead;
        files_[path] = data;
    }
    File open(const char* path, const char*) {
        if (path == nullptr) return File();
        const auto found = files_.find(path);
        return found == files_.end() ? File() : File(&found->second);
    }

private:
    std::unordered_map<std::string, HostFileData> files_;
};

}  // namespace fs

using File = fs::File;
