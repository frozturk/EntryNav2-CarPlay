#include "carplay/platform/echo_canceller.hpp"

#include <math.h>
#include <string.h>

#ifndef _WIN32
#include <dlfcn.h>
#endif

namespace carplay {
namespace platform {

namespace {

// speex_echo.h and speex_preprocess.h
const int kEchoSetSamplingRate = 24;
const int kPreprocessSetDenoise = 0;
const int kPreprocessSetNoiseSuppress = 18;
const int kPreprocessSetEchoSuppress = 20;
const int kPreprocessSetEchoSuppressActive = 22;
const int kPreprocessSetEchoState = 24;

const unsigned int kFilterMs = 64U;
// The car's microphone is quiet (speech around -42 dBFS). With 16 bit integers inside, the filter
// stops at 10 dB of cancellation on such a signal, and reaches 20 dB on a raised one.
const int kMicScale = 4;
const int kReferenceScale = 8;
// The residual suppressor works only while noise suppression is on: 3 dB, hardly audible.
const int kNoiseSuppressDb = -3;
const int kEchoSuppressDb = -50;
const int kEchoSuppressActiveDb = -20;

const double kReferenceActive = 30.0;  // RMS; the reference idles at about 6

int16_t scaled(int16_t v, int factor) {
    const int32_t x = static_cast<int32_t>(v) * factor;
    return static_cast<int16_t>(x > 32767 ? 32767 : (x < -32768 ? -32768 : x));
}

int16_t unscaled(int16_t v, int factor) {
    const int32_t half = v < 0 ? -factor / 2 : factor / 2;
    return static_cast<int16_t>((static_cast<int32_t>(v) + half) / factor);
}

double sumOfSquares(const std::vector<int16_t>& v) {
    double sum = 0.0;
    for (size_t i = 0; i < v.size(); ++i) {
        sum += static_cast<double>(v[i]) * v[i];
    }
    return sum;
}

double meanSquareDb(double sum, uint64_t samples) {
    return samples == 0U ? -99.0
                         : 10.0 * log10(sum / static_cast<double>(samples) / 1073741824.0 + 1e-10);
}

#ifndef _WIN32
template <typename Fn>
bool resolve(void* lib, const char* name, Fn& fn) {
    void* sym = dlsym(lib, name);
    memcpy(&fn, &sym, sizeof(fn));
    return sym != NULL;
}
#endif

}  // namespace

SpeexApi::SpeexApi()
    : echo_init(NULL),
      echo_destroy(NULL),
      echo_cancel(NULL),
      echo_ctl(NULL),
      preprocess_init(NULL),
      preprocess_destroy(NULL),
      preprocess_run(NULL),
      preprocess_ctl(NULL) {}

bool SpeexApi::isComplete() const {
    return echo_init != NULL && echo_destroy != NULL && echo_cancel != NULL && echo_ctl != NULL &&
           preprocess_init != NULL && preprocess_destroy != NULL && preprocess_run != NULL &&
           preprocess_ctl != NULL;
}

bool loadSpeexApi(SpeexApi& api, std::string* error_out) {
#ifdef _WIN32
    (void)api;
    if (error_out != NULL) {
        *error_out = "not available on this platform";
    }
    return false;
#else
    void* lib = dlopen("libspeexdsp.so.1", RTLD_NOW | RTLD_LOCAL);
    if (lib == NULL) {
        const char* why = dlerror();
        if (error_out != NULL) {
            *error_out = why != NULL ? why : "dlopen failed";
        }
        return false;
    }
    SpeexApi found;
    if (!resolve(lib, "speex_echo_state_init", found.echo_init) ||
        !resolve(lib, "speex_echo_state_destroy", found.echo_destroy) ||
        !resolve(lib, "speex_echo_cancellation", found.echo_cancel) ||
        !resolve(lib, "speex_echo_ctl", found.echo_ctl) ||
        !resolve(lib, "speex_preprocess_state_init", found.preprocess_init) ||
        !resolve(lib, "speex_preprocess_state_destroy", found.preprocess_destroy) ||
        !resolve(lib, "speex_preprocess_run", found.preprocess_run) ||
        !resolve(lib, "speex_preprocess_ctl", found.preprocess_ctl)) {
        dlclose(lib);
        if (error_out != NULL) {
            *error_out = "libspeexdsp.so.1 lacks a function";
        }
        return false;
    }
    api = found;  // the library stays loaded
    return true;
#endif
}

EchoCanceller::EchoCanceller(const SpeexApi& api, unsigned int sample_rate)
    : api_(api),
      rate_(sample_rate >= 8000U ? sample_rate : 8000U),
      block_(rate_ / 100U),
      echo_(NULL),
      preprocess_(NULL),
      mic_(block_),
      reference_(block_),
      clean_(block_),
      fill_(0U),
      echo_samples_(0U),
      sum_before_(0.0),
      sum_after_(0.0) {
    if (!api_.isComplete()) {
        return;
    }
    const int block = static_cast<int>(block_);
    echo_ = api_.echo_init(block, static_cast<int>(rate_ * kFilterMs / 1000U));
    preprocess_ = api_.preprocess_init(block, static_cast<int>(rate_));
    if (!ready()) {
        return;
    }
    int rate = static_cast<int>(rate_);
    int on = 1;
    int noise = kNoiseSuppressDb;
    int suppress = kEchoSuppressDb;
    int suppress_active = kEchoSuppressActiveDb;
    api_.echo_ctl(echo_, kEchoSetSamplingRate, &rate);
    api_.preprocess_ctl(preprocess_, kPreprocessSetDenoise, &on);
    api_.preprocess_ctl(preprocess_, kPreprocessSetNoiseSuppress, &noise);
    api_.preprocess_ctl(preprocess_, kPreprocessSetEchoSuppress, &suppress);
    api_.preprocess_ctl(preprocess_, kPreprocessSetEchoSuppressActive, &suppress_active);
    api_.preprocess_ctl(preprocess_, kPreprocessSetEchoState, echo_);
}

EchoCanceller::~EchoCanceller() {
    if (preprocess_ != NULL) {
        api_.preprocess_destroy(preprocess_);
    }
    if (echo_ != NULL) {
        api_.echo_destroy(echo_);
    }
}

void EchoCanceller::process(const int16_t* interleaved, size_t frames, std::vector<int16_t>& out) {
    if (interleaved == NULL || !ready()) {
        return;
    }
    for (size_t i = 0; i < frames; ++i) {
        mic_[fill_] = interleaved[2U * i];
        reference_[fill_] = interleaved[2U * i + 1U];
        if (++fill_ == block_) {
            fill_ = 0U;
            processBlock(out);
        }
    }
}

void EchoCanceller::processBlock(std::vector<int16_t>& out) {
    const double before = sumOfSquares(mic_);
    const bool heard = sumOfSquares(reference_) >
                       kReferenceActive * kReferenceActive * static_cast<double>(block_);
    for (size_t i = 0; i < block_; ++i) {
        mic_[i] = scaled(mic_[i], kMicScale);
        reference_[i] = scaled(reference_[i], kReferenceScale);
    }
    api_.echo_cancel(echo_, &mic_[0], &reference_[0], &clean_[0]);
    api_.preprocess_run(preprocess_, &clean_[0]);
    for (size_t i = 0; i < block_; ++i) {
        clean_[i] = unscaled(clean_[i], kMicScale);
    }
    if (heard) {
        echo_samples_ += block_;
        sum_before_ += before;
        sum_after_ += sumOfSquares(clean_);
    }
    out.insert(out.end(), clean_.begin(), clean_.end());
}

void EchoCanceller::levels(double& seconds, double& before_db, double& after_db) const {
    seconds = static_cast<double>(echo_samples_) / static_cast<double>(rate_);
    before_db = meanSquareDb(sum_before_, echo_samples_);
    after_db = meanSquareDb(sum_after_, echo_samples_);
}

}  // namespace platform
}  // namespace carplay
