#pragma once

#include <sstream>
#include "carplay/platform/file_util.hpp"

namespace carplay { namespace platform {

// audio-rates.conf: one LPCM rate per stream in Hz (0 is auto, the phone chooses), and how much music
// is collected before it plays.
struct AudioRates {
    enum Stream { Music, Navigation, Call, Siri, Count };
    static const unsigned kMinBufferMs = 100, kMaxBufferMs = 900;  // the queue holds 1000 ms
    unsigned hz[Count];
    unsigned music_buffer_ms;
    AudioRates() : music_buffer_ms(500U) {
        for (unsigned i = 0; i < Count; ++i) hz[i] = 0;
    }

    /// False if the file cannot be read or has a mistake; everything has its default then.
    bool load(const std::string& dir) {
        *this = AudioRates();
        std::vector<uint8_t> bytes;
        const FileReadResult result = readFileBounded(joinPath(dir, "audio-rates.conf"), 4096U, bytes);
        if (result == kFileMissing) return true;
        return result == kFileReadOk && parse(std::string(bytes.begin(), bytes.end()));
    }

    bool parse(const std::string& text) {
        static const char* const keys[Count] = {"music", "navigation", "call", "siri"};
        static const char* const values[] = {"auto", "8000", "16000", "24000", "32000", "44100"};
        static const unsigned rates[] = {0, 8000, 16000, 24000, 32000, 44100};
        AudioRates parsed;
        std::istringstream lines(text);
        std::string line;
        while (std::getline(lines, line)) {
            line = trim(line.substr(0, line.find('#')));
            if (line.empty()) continue;
            const size_t eq = line.find('=');
            if (eq == std::string::npos) return false;
            const std::string key = trim(line.substr(0, eq)), value = trim(line.substr(eq + 1));
            if (key == "music_buffer_ms") {
                if (value.empty() || value.size() > 3U ||
                    value.find_first_not_of("0123456789") != std::string::npos) return false;
                unsigned ms = 0;
                for (size_t i = 0; i < value.size(); ++i) ms = ms * 10U + static_cast<unsigned>(value[i] - '0');
                if (ms < kMinBufferMs || ms > kMaxBufferMs) return false;
                parsed.music_buffer_ms = ms;
                continue;
            }
            unsigned k = 0, v = 0;
            while (k < Count && key != keys[k]) ++k;
            while (v < 6 && value != values[v]) ++v;
            if (k == Count || v == 6) return false;
            parsed.hz[k] = rates[v];
        }
        *this = parsed;
        return true;
    }

private:
    static std::string trim(const std::string& s) {
        const size_t a = s.find_first_not_of(" \t\r");
        return a == std::string::npos ? std::string() : s.substr(a, s.find_last_not_of(" \t\r") - a + 1);
    }
};

} }  // namespace carplay::platform
