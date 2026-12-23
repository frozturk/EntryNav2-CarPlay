#ifndef CARPLAY_FACTORY_VOICE_HPP
#define CARPLAY_FACTORY_VOICE_HPP

namespace carplay { namespace platform {
// Enabled when the microphone helper and its ALSA configuration are present.
bool factoryVoiceEnabled();
void factoryVoicePause();

class FactoryVoice {
public:
    FactoryVoice() : control_(-1), child_(-1) {}
    ~FactoryVoice() { end(); }
    bool begin();
    void end();
private:
    int control_, child_;
    FactoryVoice(const FactoryVoice&) = delete;
    FactoryVoice& operator=(const FactoryVoice&) = delete;
};
} }
#endif
