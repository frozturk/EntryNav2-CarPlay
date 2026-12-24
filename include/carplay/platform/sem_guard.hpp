#ifndef CARPLAY_PLATFORM_SEM_GUARD_HPP
#define CARPLAY_PLATFORM_SEM_GUARD_HPP

// Issue #51: the car's alsa-lib (1.0.27.2) removes the semaphore of a `dshare` device when an open
// of it fails (pcm_dshare.c, label _err: snd_pcm_direct_semaphore_discard() without a look at the
// other users). All of the car's dshare devices share one semaphore (ipc_key 1024), and carplayd
// runs as root, so the removal always succeeds. BMW's player then finds its semaphore gone when it
// closes its own device and calls abort(); the head unit restarts.
//
// Later alsa-lib versions remove the semaphore only when the shared memory segment went with it,
// which is when no other process is attached. carplayd gives the old library the same rule: it
// defines semctl() itself (src/daemon/main.cpp), and libasound, loaded with dlopen(), binds to that
// definition. A removal that would take the semaphore from another process is refused with EBUSY;
// the library then releases its lock instead, as the later versions do.

namespace carplay {
namespace platform {

/// How the guard looks at the kernel's objects. Replaced in tests.
struct SemGuardOps {
    /// The key the semaphore set was made with. False: not known (the set is gone, or private).
    bool (*semKey)(int semid, long& key_out);
    /// How many processes are attached to the shared memory segment with this key.
    /// False: there is no such segment.
    bool (*shmUsers)(long key, unsigned long& users_out);
};

/// The kernel's own answers (Linux). Elsewhere both functions return false.
const SemGuardOps& systemSemGuardOps();

/// True when removing the semaphore set would take it from a process that still uses the device:
/// the shared memory segment of the same key has someone attached.
bool semRemovalHarmsOthers(int semid, const SemGuardOps& ops, long& key_out,
                           unsigned long& users_out);

struct SemGuardStats {
    unsigned long kept;     // removals refused
    unsigned long removed;  // removals let through
    long last_key;            // of the latest decision
    unsigned long last_users;
    SemGuardStats() : kept(0UL), removed(0UL), last_key(0L), last_users(0UL) {}
};

/// Counts and logs one decision. Called from the semctl() the daemon defines.
void semGuardNote(bool kept, int semid, long key, unsigned long users);
SemGuardStats semGuardStats();

}  // namespace platform
}  // namespace carplay

#endif  // CARPLAY_PLATFORM_SEM_GUARD_HPP
