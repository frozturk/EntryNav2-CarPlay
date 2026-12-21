#ifndef CARPLAY_PLATFORM_ECHO_CANCELLER_HPP
#define CARPLAY_PLATFORM_ECHO_CANCELLER_HPP

// Takes the car's loudspeakers out of the microphone signal of a call.
//
// In "Car speakers" mode CarPlay is the hands-free unit, so nobody else does this: without it the
// other side of a call hears itself. The head unit's own libspeexdsp does the work; it is loaded at
// run time and a call goes on without it when it is missing.
//
// The input is the head unit's ALSA "barge_in" device: microphone and loudspeaker signal, captured
// by the same clock. Measured in an F20: the echo comes 5.5 ms after the reference and is 6 to 8 dB
// below the driver's voice; 64 ms of filter remove 20 dB of it, the residual suppressor 2 to 5 more.

#include <stddef.h>
#include <stdint.h>

#include <string>
#include <vector>

namespace carplay {
namespace platform {

/// The libspeexdsp functions used here (its 16 bit interface).
struct SpeexApi {
    void* (*echo_init)(int frame_size, int filter_length);
    void (*echo_destroy)(void* echo);
    void (*echo_cancel)(void* echo, const int16_t* mic, const int16_t* reference, int16_t* out);
    int (*echo_ctl)(void* echo, int request, void* value);
    void* (*preprocess_init)(int frame_size, int sample_rate);
    void (*preprocess_destroy)(void* preprocess);
    int (*preprocess_run)(void* preprocess, int16_t* samples);
    int (*preprocess_ctl)(void* preprocess, int request, void* value);

    SpeexApi();
    bool isComplete() const;
};

/// Loads the library once and keeps it. False (with a reason) when it is not there.
bool loadSpeexApi(SpeexApi& api, std::string* error_out);

/// One call. Not thread safe: used by the microphone thread only.
class EchoCanceller {
public:
    EchoCanceller(const SpeexApi& api, unsigned int sample_rate);
    ~EchoCanceller();

    bool ready() const { return echo_ != NULL && preprocess_ != NULL; }
    /// `interleaved`: microphone, reference, microphone, ... Appends the cleaned microphone signal
    /// to `out`, in whole blocks of 10 ms; the rest waits for the next call.
    void process(const int16_t* interleaved, size_t frames, std::vector<int16_t>& out);
    /// Level summary for the log: seconds with sound from the car, and the microphone before and
    /// after in that time (dBFS).
    void levels(double& seconds, double& before_db, double& after_db) const;

private:
    EchoCanceller(const EchoCanceller&) = delete;
    EchoCanceller& operator=(const EchoCanceller&) = delete;
    void processBlock(std::vector<int16_t>& out);

    const SpeexApi api_;
    const unsigned int rate_;
    const size_t block_;
    void* echo_;
    void* preprocess_;
    std::vector<int16_t> mic_;
    std::vector<int16_t> reference_;
    std::vector<int16_t> clean_;
    size_t fill_;
    uint64_t echo_samples_;
    double sum_before_;
    double sum_after_;
};

}  // namespace platform
}  // namespace carplay

#endif  // CARPLAY_PLATFORM_ECHO_CANCELLER_HPP
