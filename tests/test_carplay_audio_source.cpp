// CarPlay's vMOST audio source (24.70): answers to the ConnectionMaster and the stream manager.

#include "carplay/platform/carplay_audio_source.hpp"
#include "test_support.hpp"

#include <string>
#include <vector>

namespace plat = carplay::platform;

namespace {

struct Sent {
    uint16_t addr;
    uint8_t fblock;
    uint8_t inst;
    uint16_t fkt;
    uint32_t op;
    std::vector<uint8_t> data;
};

class Port : public plat::CarPlayAudioSourcePort {
public:
    std::vector<Sent> sent;
    virtual bool send(uint16_t addr, uint8_t fblock, uint8_t inst, uint16_t fkt, uint32_t op,
                      const uint8_t* data, size_t len) {
        Sent s;
        s.addr = addr;
        s.fblock = fblock;
        s.inst = inst;
        s.fkt = fkt;
        s.op = op;
        s.data.assign(data, data + len);
        sent.push_back(s);
        return true;
    }
    virtual void log(const std::string&) {}
};

bool feed(plat::CarPlayAudioSource& src, uint8_t fb, uint8_t inst, uint16_t fkt, uint32_t op,
          const char* hex, int64_t now = 0) {
    const std::vector<uint8_t> d = test_support::hexToBytes(hex);
    plat::VmostMsgView v;
    v.addr = 0x0100U;
    v.fblock = fb;
    v.inst = inst;
    v.fkt = fkt;
    v.op = op;
    v.len = static_cast<uint16_t>(d.size());
    v.data = d.empty() ? NULL : &d[0];
    return src.onMessage(v, now);
}

#define CHECK_SENT(s, a, fb, in, fn, o, hex) \
    do {                                     \
        CHECK_EQ((s).addr, a);               \
        CHECK_EQ(unsigned((s).fblock), fb);  \
        CHECK_EQ(unsigned((s).inst), in);    \
        CHECK_EQ((s).fkt, fn);               \
        CHECK_EQ((s).op, o);                 \
        CHECK_BYTES_EQ((s).data, test_support::hexToBytes(hex)); \
    } while (0)

TEST_CASE(answersRequestConnection) {
    Port p;
    plat::CarPlayAudioSource src(p);
    CHECK(feed(src, 0x24, 0x70, 0xCE5, 6, "a601ec00031500"));  // as seen in zukica's car
    REQUIRE(p.sent.size() == 1U);
    CHECK_SENT(p.sent[0], 0x0100, 0x24U, 0x70U, 0xCE5, 0xDU, "a601ec0001");
    CHECK_EQ(src.connectionRequests(), 1U);
}

TEST_CASE(callSourceIsASecondBlock) {
    Port p;
    plat::CarPlayAudioSource src(p, plat::kTelephoneFblock, plat::kCarPlayTelephoneInst);
    CHECK(!feed(src, 0x24, 0x70, 0x101, 2, "02"));  // the music source's
    CHECK(feed(src, 0x50, 0x04, 0x101, 2, "01"));
    REQUIRE(p.sent.size() == 1U);
    CHECK_SENT(p.sent[0], 0xFFFF, 0xF3U, 0x08U, 0x200, 2U, "50040102");  // mono
    CHECK(!feed(src, 0xF3, 0x08, 0x200, 0xC, "2470010400010203"));
    CHECK(feed(src, 0xF3, 0x08, 0x200, 0xC, "500401020607"));
    REQUIRE(p.sent.size() == 2U);
    CHECK_SENT(p.sent[1], 0x0100, 0x50U, 0x04U, 0x101, 0xCU, "01000607");
    CHECK(feed(src, 0x50, 0x04, 0x103, 2, "0102"));
    CHECK(src.active(1U));
    // It has three sources, and the car's telephone functions are not ours.
    CHECK(feed(src, 0x50, 0x04, 0x101, 2, "04"));
    CHECK_EQ(p.sent.back().op, 0xFU);
    CHECK(feed(src, 0x50, 0x04, 0x410, 1, ""));
    CHECK_EQ(p.sent.back().op, 0xFU);
}

TEST_CASE(allocatesAndGivesBack) {
    Port p;
    plat::CarPlayAudioSource src(p);
    feed(src, 0x24, 0x70, 0x101, 2, "02");
    REQUIRE(p.sent.size() == 1U);
    CHECK_SENT(p.sent[0], 0xFFFF, 0xF3U, 0x08U, 0x200, 2U, "24700204");
    CHECK(!feed(src, 0xF3, 0x08, 0x200, 0xC, "240c020400010203"));  // the USB player's
    CHECK(feed(src, 0xF3, 0x08, 0x200, 0xC, "2470020400010203"));
    REQUIRE(p.sent.size() == 2U);
    CHECK_SENT(p.sent[1], 0x0100, 0x24U, 0x70U, 0x101, 0xCU, "020000010203");
    CHECK(src.allocated(2));
    feed(src, 0x24, 0x70, 0x101, 2, "02");  // asked again: the same channels, at once
    REQUIRE(p.sent.size() == 3U);
    CHECK_SENT(p.sent[2], 0x0100, 0x24U, 0x70U, 0x101, 0xCU, "020000010203");
    feed(src, 0x24, 0x70, 0x103, 2, "0202");
    CHECK(src.active(2));
    CHECK_SENT(p.sent[3], 0x0100, 0x24U, 0x70U, 0x103, 0xCU, "0202");
    feed(src, 0x24, 0x70, 0x102, 2, "02");
    CHECK(!src.active(2));
    CHECK_SENT(p.sent[4], 0xFFFF, 0xF3U, 0x08U, 0x201, 2U, "24700200010203");
    feed(src, 0xF3, 0x08, 0x201, 0xC, "247002");
    CHECK_SENT(p.sent[5], 0x0100, 0x24U, 0x70U, 0x102, 0xCU, "02");
    CHECK(!src.allocated(2));
}

TEST_CASE(pausedSourceStaysConnected) {
    Port p;
    plat::CarPlayAudioSource src(p);
    feed(src, 0x24, 0x70, 0x103, 2, "0202");
    CHECK(src.active(2));
    CHECK(!src.paused(2));
    feed(src, 0x24, 0x70, 0x103, 2, "0201");  // as seen in the car when a call starts
    CHECK(src.active(2));
    CHECK(src.paused(2));
    CHECK(!src.paused(4));
    feed(src, 0x24, 0x70, 0x103, 2, "0202");
    CHECK(!src.paused(2));
    feed(src, 0x24, 0x70, 0x103, 2, "0201");
    feed(src, 0x24, 0x70, 0x103, 2, "0200");
    CHECK(!src.active(2));
    CHECK(!src.paused(2));
    CHECK(!src.paused(0));
    CHECK(!src.paused(10));
}

TEST_CASE(promptSourceIsMono) {
    Port p;
    plat::CarPlayAudioSource src(p);
    feed(src, 0x24, 0x70, 0x101, 2, "04");
    CHECK_SENT(p.sent[0], 0xFFFF, 0xF3U, 0x08U, 0x200, 2U, "24700402");
}

TEST_CASE(silentStreamManagerDoesNotHangTheCar) {
    Port p;
    plat::CarPlayAudioSource src(p);
    feed(src, 0x24, 0x70, 0x101, 2, "02", 1000);
    src.tick(4000);
    CHECK_EQ(p.sent.size(), size_t(1));
    feed(src, 0x24, 0x70, 0x101, 2, "02", 1500);  // meanwhile: busy
    CHECK_SENT(p.sent[1], 0x0100, 0x24U, 0x70U, 0x101, 0xFU, "4000");
    src.tick(4001);
    REQUIRE(p.sent.size() == 3U);
    CHECK_SENT(p.sent[2], 0x0100, 0x24U, 0x70U, 0x101, 0xFU, "4000");
    feed(src, 0xF3, 0x08, 0x200, 0xC, "2470020400010203");  // too late: not taken
    CHECK(!src.allocated(2));
    CHECK_EQ(p.sent.size(), size_t(3));
    feed(src, 0x24, 0x70, 0x101, 2, "02", 5000);
    feed(src, 0xF3, 0x08, 0x200, 0xF, "247002");  // refused
    CHECK_SENT(p.sent[4], 0x0100, 0x24U, 0x70U, 0x101, 0xFU, "4000");
}

TEST_CASE(refusesWhatItDoesNotHave) {
    Port p;
    plat::CarPlayAudioSource src(p);
    feed(src, 0x24, 0x70, 0xC9D, 1, "");
    feed(src, 0x24, 0x70, 0xC40, 6, "1234ff");
    feed(src, 0x24, 0x70, 0x101, 1, "");
    feed(src, 0x24, 0x70, 0x101, 2, "");
    feed(src, 0x24, 0x70, 0x101, 2, "0a");
    feed(src, 0x24, 0x70, 0x103, 2, "02");
    feed(src, 0x24, 0x70, 0xCE5, 6, "a601");
    REQUIRE(p.sent.size() == 7U);
    CHECK_SENT(p.sent[0], 0x0100, 0x24U, 0x70U, 0xC9D, 0xFU, "03");
    CHECK_SENT(p.sent[1], 0x0100, 0x24U, 0x70U, 0xC40, 0x9U, "123403");
    CHECK_SENT(p.sent[2], 0x0100, 0x24U, 0x70U, 0x101, 0xFU, "04");
    CHECK_SENT(p.sent[3], 0x0100, 0x24U, 0x70U, 0x101, 0xFU, "05");
    CHECK_SENT(p.sent[4], 0x0100, 0x24U, 0x70U, 0x101, 0xFU, "060a");
    CHECK_SENT(p.sent[5], 0x0100, 0x24U, 0x70U, 0x103, 0xFU, "05");
    CHECK_SENT(p.sent[6], 0x0100, 0x24U, 0x70U, 0xCE5, 0x9U, "a60103");
    CHECK(!feed(src, 0x24, 0x0E, 0x101, 2, "01"));
    CHECK(!feed(src, 0x24, 0x70, 0x101, 0xC, "01"));
    CHECK(!feed(src, 0xF3, 0x08, 0x200, 0xC, "24700a04"));
}

TEST_CASE(readsTheConnectionTable) {
    std::vector<uint16_t> t;
    const std::vector<uint8_t> d = test_support::hexToBytes("000000010203150203");
    CHECK(plat::parseConnectionTable(&d[0], d.size(), t));
    REQUIRE(t.size() == 2U);
    CHECK_EQ(t[0], 0x001);
    CHECK_EQ(t[1], 0x315);
    CHECK(!plat::parseConnectionTable(&d[0], 1U, t));
}

}  // namespace

int main() { return test_support::runAll("test_carplay_audio_source"); }
