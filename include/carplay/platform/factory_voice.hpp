#ifndef CARPLAY_FACTORY_VOICE_HPP
#define CARPLAY_FACTORY_VOICE_HPP

#include <string>

namespace carplay { namespace platform {
// Enabled when the microphone helper and its ALSA configuration are present.
bool factoryVoiceEnabled();
/// BMW's hands-free processing runs for a call now (any thread).
bool factoryVoiceReady();
void factoryVoicePause();

class FactoryVoice {
public:
    /// The helper is bmw_voice beside the running program; tests pass their own.
    explicit FactoryVoice(const std::string& helper = std::string())
        : control_(-1), child_(-1), helper_(helper) {}
    ~FactoryVoice() { end(); }
    bool begin();
    /// Releases the BMW profile. Returns only after the helper is gone, killed if it has to be.
    void end();
private:
    int control_, child_;
    std::string helper_;
    FactoryVoice(const FactoryVoice&) = delete;
    FactoryVoice& operator=(const FactoryVoice&) = delete;
};
} }
#endif
