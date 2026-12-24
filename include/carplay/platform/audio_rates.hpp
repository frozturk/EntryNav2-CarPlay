#pragma once

#include <sstream>
#include "carplay/platform/file_util.hpp"

namespace carplay { namespace platform {

// audio-rates.conf: one LPCM rate per stream in Hz. 0 is auto, the phone chooses.
struct AudioRates {
    enum Stream { Music, Navigation, Call, Siri, Count };
    unsigned hz[Count];
    AudioRates() {
        for (unsigned i = 0; i < Count; ++i) hz[i] = 0;
    }

    /// False if the file cannot be read or has a mistake; every stream is on auto then.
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
