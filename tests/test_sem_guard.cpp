// Issue #51: the guard that keeps the car's alsa-lib from removing a semaphore other processes use.
#include "test_support.hpp"

#include <string.h>

#ifndef _WIN32
#include <sys/ipc.h>
#include <sys/sem.h>
#include <sys/shm.h>
#include <unistd.h>
#endif

#include <string>
#include <vector>

#include "carplay/platform/evo_process.hpp"
#include "carplay/platform/sem_guard.hpp"

namespace {

namespace plat = carplay::platform;

std::string g_argv0_exe;

struct FakeKernel {
    bool has_sem;
    long sem_key;
    bool has_shm;
    unsigned long shm_users;
    long asked_shm_key;
    FakeKernel() : has_sem(true), sem_key(1024L), has_shm(true), shm_users(0UL), asked_shm_key(-1L) {}
};

FakeKernel g_fake;

bool fakeSemKey(int semid, long& key_out) {
    if (!g_fake.has_sem || semid != 7) {
        return false;
    }
    key_out = g_fake.sem_key;
    return true;
}

bool fakeShmUsers(long key, unsigned long& users_out) {
    g_fake.asked_shm_key = key;
    if (!g_fake.has_shm) {
        return false;
    }
    users_out = g_fake.shm_users;
    return true;
}

const plat::SemGuardOps kFakeOps = {&fakeSemKey, &fakeShmUsers};

}  // namespace

TEST_CASE(semaphoreOfAnotherUserIsKept) {
    // BMW's player has the sound device (it is attached to the segment); our open of it failed.
    g_fake = FakeKernel();
    g_fake.shm_users = 1UL;
    long key = 0L;
    unsigned long users = 0UL;
    CHECK(plat::semRemovalHarmsOthers(7, kFakeOps, key, users));
    CHECK_EQ(1024L, key);
    CHECK_EQ(1UL, users);
    CHECK_EQ(1024L, g_fake.asked_shm_key);

    g_fake.shm_users = 3UL;
    CHECK(plat::semRemovalHarmsOthers(7, kFakeOps, key, users));
    CHECK_EQ(3UL, users);
}

TEST_CASE(semaphoreNobodyElseUsesIsRemoved) {
    long key = 0L;
    unsigned long users = 9UL;
    // The last user closes: alsa-lib removed the segment first.
    g_fake = FakeKernel();
    g_fake.has_shm = false;
    CHECK(!plat::semRemovalHarmsOthers(7, kFakeOps, key, users));
    CHECK_EQ(0UL, users);
    // A segment that somebody left behind, with nobody attached.
    g_fake = FakeKernel();
    g_fake.shm_users = 0UL;
    CHECK(!plat::semRemovalHarmsOthers(7, kFakeOps, key, users));
    // A semaphore the guard knows nothing about is not its business.
    g_fake = FakeKernel();
    g_fake.has_sem = false;
    g_fake.shm_users = 2UL;
    CHECK(!plat::semRemovalHarmsOthers(7, kFakeOps, key, users));
    CHECK(!plat::semRemovalHarmsOthers(8, kFakeOps, key, users));
    const plat::SemGuardOps none = {NULL, NULL};
    CHECK(!plat::semRemovalHarmsOthers(7, none, key, users));
}

TEST_CASE(decisionsAreCounted) {
    const plat::SemGuardStats before = plat::semGuardStats();
    plat::semGuardNote(true, 7, 1024L, 1UL);
    plat::semGuardNote(true, 7, 1024L, 1UL);
    plat::semGuardNote(false, 7, 1024L, 0UL);
    const plat::SemGuardStats after = plat::semGuardStats();
    CHECK_EQ(before.kept + 2UL, after.kept);
    CHECK_EQ(before.removed + 1UL, after.removed);
}

#ifndef _WIN32
TEST_CASE(kernelIsAskedForTheRealObjects) {
    const key_t key = static_cast<key_t>(0x43510000L | (static_cast<long>(getpid()) & 0xffffL));
    const int semid = semget(key, 1, IPC_CREAT | IPC_EXCL | 0600);
    REQUIRE(semid >= 0);
    const int shmid = shmget(key, 64, IPC_CREAT | IPC_EXCL | 0600);
    if (shmid < 0) {
        semctl(semid, 0, IPC_RMID, NULL);
    }
    REQUIRE(shmid >= 0);
    const plat::SemGuardOps& ops = plat::systemSemGuardOps();
    long seen_key = 0L;
    unsigned long users = 0UL;

    CHECK(!plat::semRemovalHarmsOthers(semid, ops, seen_key, users));  // nobody attached
    CHECK_EQ(static_cast<long>(key), seen_key);

    void* const mem = shmat(shmid, NULL, 0);
    CHECK(mem != reinterpret_cast<void*>(-1));
    CHECK(plat::semRemovalHarmsOthers(semid, ops, seen_key, users));
    CHECK_EQ(1UL, users);

    if (mem != reinterpret_cast<void*>(-1)) {
        shmdt(mem);
    }
    CHECK(!plat::semRemovalHarmsOthers(semid, ops, seen_key, users));
    shmctl(shmid, IPC_RMID, NULL);
    CHECK(!plat::semRemovalHarmsOthers(semid, ops, seen_key, users));  // the segment is gone
    CHECK_EQ(0, semctl(semid, 0, IPC_RMID, NULL));
    CHECK(!plat::semRemovalHarmsOthers(semid, ops, seen_key, users));  // and the semaphore
}

TEST_CASE(carplaydAnswersSemctlForLoadedLibraries) {
    // The real program: its semctl() must be the one a dlopen()ed library gets, must refuse to
    // remove a semaphore while a second user is attached, and must remove it afterwards.
    REQUIRE(!g_argv0_exe.empty());
    const size_t slash = g_argv0_exe.find_last_of('/');
    const std::string daemon_bin =
        (slash != std::string::npos ? g_argv0_exe.substr(0, slash + 1U) : std::string("./")) +
        "carplayd";
    std::vector<std::string> args;
    args.push_back("--sem-guard-check");
    std::string out;
    plat::CommandReport rep;
    CHECK(plat::runCommand(daemon_bin, args, out, 5000, &rep));
    CHECK_EQ(0, rep.exit_code);
    CHECK(out.find("@ok|sem_guard|kept=1 removed=1") != std::string::npos);
    if (out.find("@ok|sem_guard|") == std::string::npos) {
        fprintf(stderr, "carplayd --sem-guard-check: %s%s\n", out.c_str(), rep.text.c_str());
    }
}
#endif

int main(int argc, char** argv) {
    if (argc > 0 && argv[0] != NULL) {
        g_argv0_exe = argv[0];
    }
    return test_support::runAll("test_sem_guard");
}
