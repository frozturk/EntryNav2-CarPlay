#pragma once

#include "carplay/platform/file_util.hpp"

namespace carplay {
namespace platform {
namespace autostart {

static const char kKey[] = "autostart_delay_sec";
static const size_t kMaxBytes = 65536U;
struct Preset {
    long seconds;
    const char* value;
    unsigned text_id;
};
static const Preset kPresets[] = {{3, "3", 71U}, {5, "5", 72U}, {10, "10", 73U}, {15, "15", 74U}};
static const size_t kCount = sizeof(kPresets) / sizeof(kPresets[0]);
static const size_t kDefault = 2U;  // 10 s

// The HMI runs before carplayd. Keep the last assignment, matching the daemon,
// and edit only its value so comments and unrelated settings survive.
struct Setting {
    std::string content;
    size_t offset;
    size_t length;
    size_t index;

    Setting() : offset(std::string::npos), length(0), index(kDefault) {}

    bool load(const std::string& path) {
        *this = Setting();
        std::vector<uint8_t> bytes;
        const FileReadResult result = readFileBounded(path, kMaxBytes, bytes);
        if (result == kFileMissing) return true;
        if (result != kFileReadOk) return false;
        content.assign(bytes.begin(), bytes.end());
        for (size_t start = 0; start < content.size();) {
            const size_t end = content.find('\n', start);
            const size_t pos = start;
            start = end == std::string::npos ? content.size() : end + 1;
            std::string line = content.substr(pos, end - pos);
            const size_t comment = line.find('#');
            if (comment != std::string::npos) line.erase(comment);
            const size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            const size_t key = line.find_first_not_of(" \t\r");
            if (key >= eq) continue;
            const size_t key_end = line.find_last_not_of(" \t\r", eq - 1);
            if (line.compare(key, key_end - key + 1, kKey) != 0) continue;
            const size_t value = line.find_first_not_of(" \t\r", eq + 1);
            offset = pos + (value == std::string::npos ? eq + 1 : value);
            length = value == std::string::npos ? 0 : line.find_last_not_of(" \t\r") + 1 - value;
            index = kDefault;
            for (size_t i = 0; i < kCount; ++i) {
                if (content.compare(offset, length, kPresets[i].value) == 0) index = i;
            }
        }
        return true;
    }

    bool advance(const std::string& path) {
        if (!load(path)) return false;
        const size_t next = (index + 1) % kCount;
        if (offset == std::string::npos) {
            if (!content.empty() && content.back() != '\n') content += '\n';
            content += std::string(kKey) + "=" + kPresets[next].value + "\n";
        } else {
            content.replace(offset, length, kPresets[next].value);
        }
        if (content.size() > kMaxBytes ||
            !writeFileAtomic(path, reinterpret_cast<const uint8_t*>(content.data()), content.size()))
            return false;
        index = next;
        return true;
    }
};

}  // namespace autostart
}  // namespace platform
}  // namespace carplay
