#include "carplay/platform/sem_guard.hpp"

#ifndef _WIN32
#include <dlfcn.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/sem.h>
#include <sys/shm.h>
#include <sys/types.h>
#endif

#include "carplay/platform/log.hpp"

namespace carplay {
namespace platform {

namespace {

const char* const kTag = "sem_guard";

#ifndef _WIN32
typedef int (*SemctlFn)(int, int, int, ...);

/// libc's semctl(): the daemon's own definition must not be asked.
SemctlFn libcSemctl() {
    static SemctlFn fn = NULL;
    if (fn == NULL) {
        void* const sym = dlsym(RTLD_NEXT, "semctl");
        if (sym != NULL) {
            memcpy(&fn, &sym, sizeof(fn));
        } else {
            fn = &::semctl;  // no other definition: this one is libc's
        }
    }
    return fn;
}

bool systemSemKey(int semid, long& key_out) {
    struct semid_ds ds;
    memset(&ds, 0, sizeof(ds));
    if (libcSemctl()(semid, 0, IPC_STAT, &ds) != 0) {
        return false;
    }
    key_out = static_cast<long>(ds.sem_perm.__key);
    return ds.sem_perm.__key != IPC_PRIVATE;
}

bool systemShmUsers(long key, unsigned long& users_out) {
    const int shmid = shmget(static_cast<key_t>(key), 0, 0);
    if (shmid < 0) {
        return false;
    }
    struct shmid_ds ds;
    memset(&ds, 0, sizeof(ds));
    if (shmctl(shmid, IPC_STAT, &ds) != 0) {
        return false;
    }
    users_out = static_cast<unsigned long>(ds.shm_nattch);
    return true;
}
#else
bool systemSemKey(int, long&) { return false; }
bool systemShmUsers(long, unsigned long&) { return false; }
#endif

volatile unsigned long g_kept = 0UL;
volatile unsigned long g_removed = 0UL;
volatile long g_last_key = 0L;
volatile unsigned long g_last_users = 0UL;

}  // namespace

const SemGuardOps& systemSemGuardOps() {
    static const SemGuardOps ops = {&systemSemKey, &systemShmUsers};
    return ops;
}

bool semRemovalHarmsOthers(int semid, const SemGuardOps& ops, long& key_out,
                           unsigned long& users_out) {
    key_out = 0L;
    users_out = 0UL;
    if (ops.semKey == NULL || ops.shmUsers == NULL || !ops.semKey(semid, key_out)) {
        return false;
    }
    if (!ops.shmUsers(key_out, users_out)) {
        users_out = 0UL;
        return false;
    }
    return users_out > 0UL;
}

void semGuardNote(bool kept, int semid, long key, unsigned long users) {
    g_last_key = key;
    g_last_users = users;
    if (kept) {
        const unsigned long n = __sync_add_and_fetch(&g_kept, 1UL);
        // The sign that #51 would have happened here. Not once per retry: 1, 2, 4, 8, ...
        if ((n & (n - 1UL)) == 0UL) {
            CARPLAY_LOG_WARN(kTag, "kept semaphore %d (key %ld): %lu other user(s) of the sound "
                             "device; the car's library wanted to remove it (%lu time(s) so far)",
                             semid, key, users, n);
        }
    } else {
        __sync_add_and_fetch(&g_removed, 1UL);
    }
}

SemGuardStats semGuardStats() {
    SemGuardStats s;
    s.kept = __sync_add_and_fetch(&g_kept, 0UL);
    s.removed = __sync_add_and_fetch(&g_removed, 0UL);
    s.last_key = g_last_key;
    s.last_users = g_last_users;
    return s;
}

}  // namespace platform
}  // namespace carplay
