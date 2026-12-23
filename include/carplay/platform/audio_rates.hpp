#pragma once

#include <sstream>
#include "carplay/platform/file_util.hpp"
#include "carplay/platform/service_contract.hpp"

namespace carplay { namespace platform {

// Shared by iDrive and the receiver. Preserve the old switches until the first menu edit.
struct AudioRates {
    enum Stream { Music, Navigation, Call, Siri, SpeechMin, Count };
    unsigned hz[Count];
    AudioRates() {
        hz[Music] = 44100;
        hz[Navigation] = hz[Call] = hz[Siri] = hz[SpeechMin] = 0;
    }
    static const char* key(unsigned stream) {
        static const char* const keys[] = {"music", "navigation", "call", "siri", "speech_min"};
        return keys[stream];
    }
    static unsigned rate(unsigned index) {
        static const unsigned rates[] = {0, 8000, 16000, 24000, 32000, 44100};
        return rates[index % 6];
    }
    unsigned index(unsigned stream) const {
        for (unsigned i = 0; i < 6; ++i)
            if (hz[stream] == rate(i)) return i;
        return 0;
    }
    void advance(Stream stream) {
        hz[stream] = rate(index(stream) + 1);
        // Auto already includes 8 kHz, the lowest supported PCM rate.
        if (stream == SpeechMin && hz[stream] == 8000) hz[stream] = 16000;
    }

    bool load(const std::string& dir) {
        *this = AudioRates();
        if (pathExists(joinPath(dir, contract::kNavRateFlag))) hz[Navigation] = 44100;
        if (pathExists(joinPath(dir, contract::kCallRateFlag))) hz[Call] = 44100;
        std::vector<uint8_t> bytes;
        const FileReadResult result = readFileBounded(joinPath(dir, "audio-rates.conf"), 1024, bytes);
        if (result == kFileMissing) return true;
        if (result != kFileReadOk) return false;
        AudioRates parsed = *this;
        std::istringstream lines(std::string(bytes.begin(), bytes.end()));
        std::string line;
        while (std::getline(lines, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.empty()) continue;
            const size_t eq = line.find('=');
            if (eq == std::string::npos) return false;
            const std::string name = line.substr(0, eq);
            const std::string value = line.substr(eq + 1);
            unsigned stream = 0;
            while (stream < Count && name != key(stream)) ++stream;
            if (stream == Count || value.empty() || value.find_first_not_of("0123456789") != std::string::npos)
                return false;
            std::istringstream number(value);
            if (!(number >> parsed.hz[stream]) || rate(parsed.index(stream)) != parsed.hz[stream])
                return false;
            if (stream == SpeechMin && parsed.hz[stream] == 8000) parsed.hz[stream] = 0;
        }
        *this = parsed;
        return true;
    }
    bool save(const std::string& dir) const {
        std::ostringstream text;
        for (unsigned i = 0; i < Count; ++i) text << key(i) << "=" << hz[i] << "\n";
        const std::string body = text.str();
        return writeFileAtomic(joinPath(dir, "audio-rates.conf"),
                               reinterpret_cast<const uint8_t*>(body.data()), body.size());
    }
};

} }  // namespace carplay::platform
