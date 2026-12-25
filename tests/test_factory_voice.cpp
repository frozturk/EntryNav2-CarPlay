// FactoryVoice: starts, releases and, if it hangs, kills the BMW call microphone helper.
// Small shell scripts stand in for bmw_voice, which needs BMW's speech service.

#include "carplay/platform/factory_voice.hpp"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __linux__
#include <errno.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <string>
#include <vector>

#include "carplay/platform/file_util.hpp"
#include "carplay/platform/net_compat.hpp"
#include "test_support.hpp"

#ifdef __linux__
namespace {

namespace plat = carplay::platform;

struct HelperScript {
    std::string dir, path;
    explicit HelperScript(const std::string& body) {
        char name[] = "/tmp/factory-voice-XXXXXX";
        REQUIRE(mkdtemp(name) != NULL);
        dir = name;
        path = dir + "/helper";
        const std::string text = "#!/bin/sh\nD=" + dir + "\necho $$ > $D/pid\n" + body;
        REQUIRE(plat::writeFileAtomic(path, reinterpret_cast<const uint8_t*>(text.data()), text.size()));
        REQUIRE(chmod(path.c_str(), 0700) == 0);
        setenv("ENTRYNAV2_FACTORY_CALL", "mic", 1);
    }
    ~HelperScript() {
        unsetenv("ENTRYNAV2_FACTORY_CALL");
        plat::removeFile(path);
        plat::removeFile(dir + "/pid");
        plat::removeFile(dir + "/released");
        rmdir(dir.c_str());
    }
    bool released() const { return plat::pathExists(dir + "/released"); }
    /// The helper ran and no longer exists, not even as a zombie.
    bool gone() const {
        std::vector<uint8_t> raw;
        if (plat::readFileBounded(dir + "/pid", 32U, raw) != plat::kFileReadOk) return false;
        const int pid = atoi(std::string(raw.begin(), raw.end()).c_str());
        return pid > 1 && kill(pid, 0) != 0 && errno == ESRCH;
    }
};

}  // namespace

TEST_CASE(helperHoldsTheProfileUntilTheCallEnds) {
    HelperScript helper("echo FACTORY_READY\ncat >/dev/null\n: > $D/released\n");
    plat::FactoryVoice voice(helper.path);
    CHECK(!plat::factoryVoiceReady());
    REQUIRE(voice.begin());
    CHECK(plat::factoryVoiceReady());
    CHECK(!helper.released());
    CHECK(!voice.begin());  // one call at a time
    voice.end();
    CHECK(!plat::factoryVoiceReady());
    CHECK(helper.released());
    CHECK(helper.gone());
}

TEST_CASE(helperThatFailsToStartIsReported) {
    HelperScript helper("echo 'BUSY or device unavailable'\nexit 3\n");
    plat::FactoryVoice voice(helper.path);
    CHECK(!voice.begin());
    CHECK(helper.gone());
    plat::FactoryVoice missing(helper.dir + "/not-there");
    CHECK(!missing.begin());
}

TEST_CASE(helperIsNotStartedWhenTheSettingIsOff) {
    HelperScript helper("echo FACTORY_READY\ncat >/dev/null\n");
    unsetenv("ENTRYNAV2_FACTORY_CALL");
    plat::FactoryVoice voice(helper.path);
    CHECK(!voice.begin());
    CHECK(!plat::pathExists(helper.dir + "/pid"));
}

TEST_CASE(helperThatIgnoresTheEndOfTheCallGetsSigterm) {
    HelperScript helper("trap ': > $D/released; exit 0' TERM\necho FACTORY_READY\n"
                        "while :; do sleep 0.05; done\n");
    plat::FactoryVoice voice(helper.path);
    REQUIRE(voice.begin());
    voice.end();
    CHECK(helper.released());
    CHECK(helper.gone());
}

TEST_CASE(stuckHelperIsKilled) {
    HelperScript helper("trap '' TERM\necho FACTORY_READY\nwhile :; do sleep 0.05; done\n");
    plat::FactoryVoice voice(helper.path);
    REQUIRE(voice.begin());
    const int64_t start = plat::monotonicMillis();
    voice.end();
    CHECK(plat::monotonicMillis() - start < 8000);
    CHECK(helper.gone());
}
#endif

int main() { return test_support::runAll("test_factory_voice"); }
