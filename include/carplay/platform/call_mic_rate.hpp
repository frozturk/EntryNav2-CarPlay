#ifndef CARPLAY_PLATFORM_CALL_MIC_RATE_HPP
#define CARPLAY_PLATFORM_CALL_MIC_RATE_HPP

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <vector>

namespace carplay { namespace platform {

// Keep the verified BMW ALSA capture configuration for 44.1 kHz phone calls.
// The phone's bidirectional stream still requires 44.1 kHz uplink samples.
inline unsigned callCaptureRate(unsigned wire_rate, bool factory_mono) {
    return factory_mono && wire_rate == 44100U ? 16000U : wire_rate;
}

// Streaming mono 16 -> 44.1 kHz polyphase interpolation. The fractional clock
// and filter history belong to one capture session, including short ALSA reads.
class CallMicUpsampler {
    enum { kPhases = 441, kStep = 160, kTaps = 24 };
    struct Kernel {
        int32_t weights[kPhases][kTaps];
        Kernel() {
            const double pi = 3.141592653589793;
            for (int p = 0; p < kPhases; ++p) {
                double coeff[kTaps], sum = 0.0;
                for (int i = 0; i < kTaps; ++i) {
                    const double x = i - kTaps / 2 + static_cast<double>(p) / kPhases;
                    const double sinc = x == 0 ? 1.0 : sin(pi*x) / (pi*x);
                    coeff[i] = sinc * (0.5 + 0.5*cos(2*pi*x/kTaps));
                    sum += coeff[i];
                }
                int32_t residual = 32768;
                for (int i = 0; i < kTaps; ++i) {
                    weights[p][i] = static_cast<int32_t>(floor(32768*coeff[i]/sum + 0.5));
                    residual -= weights[p][i];
                }
                weights[p][kTaps/2] += residual;
            }
        }
    };
    int16_t history_[kTaps];
    int phase_;
public:
    CallMicUpsampler() : history_(), phase_(0) {}

    void convert(const int16_t* in, size_t count, std::vector<int16_t>& out) {
        static const Kernel kernel;
        out.clear();
        out.reserve((count*kPhases + kStep-1)/kStep);
        for (size_t j = 0; j < count; ++j) {
            for (int i = kTaps-1; i > 0; --i) history_[i] = history_[i-1];
            history_[0] = in[j];
            while (phase_ < kPhases) {
                int64_t sum = 0;
                for (int i = 0; i < kTaps; ++i)
                    sum += static_cast<int64_t>(history_[i])*kernel.weights[phase_][i];
                const int64_t sample = (sum + (sum < 0 ? -16384 : 16384))/32768;
                out.push_back(static_cast<int16_t>(sample < -32768 ? -32768 :
                                                   sample > 32767 ? 32767 : sample));
                phase_ += kStep;
            }
            phase_ -= kPhases;
        }
    }
};

} }
#endif
