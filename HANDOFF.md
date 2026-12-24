# Handoff: fixes that still need work or a car test

State of 2026-12-24. This file is written for the coding agent that continues the work.

You are on `fix/v0.4.3-needs-car-test`. It contains `fix/v0.4.3-verified` (fixes seen working in the car) plus the changes below, which build and pass their host tests but are not proven in a car. `git diff fix/v0.4.3-verified...HEAD` is exactly the unproven part.

The project: `carplayd` (a daemon) and `EntryCarPlay` (a plugin inside BMW's `HmiMain3D` process) give a BMW EntryNav2 head unit CarPlay. Read `docs/BUILD.md` before building and `docs/CONNECTIVITY.md` before touching audio or Bluetooth.

## How to work

1. Take the tasks in order. Task 1 has the strongest evidence and the biggest effect.
2. For each task: write a host test that fails on the current code, fix, run all host tests, run the GCC 4.7 ARM build, commit. One task per commit or branch.
3. Report what is proven, what is suspected and what only a car can show. A host pass is "ready for a car test", not "fixed".
4. When a fix has passed in the car, move it to `fix/v0.4.3-verified`.
5. Ask the owner before each of these: installing in the car, pushing, opening a PR, commenting on an issue, publishing a release.

Remove this file before the branch is merged into `main`.

## Task 1: #51 (also #47, #12), the head unit restarts with "Car speakers" on

**Symptom.** Bluetooth music is playing, CarPlay starts and takes the speakers. BMW's `vmostAuxInBT` and `MediaManagementServer` abort seconds later and the head unit restarts.

**Cause, found on 2026-12-24. No fix for it is in the code yet.** Our own failed `snd_pcm_open()` breaks a semaphore that BMW's player shares with us.

- The car's PCMs `01ch` to `7ch` are `dshare` devices that all use `ipc_key 1024`, so they share one semaphore set across processes. `entertainment` is a `plug` on `01ch`.
- The car has alsa-lib 1.0.27.2. When a channel is taken, `snd_pcm_dshare_open()` fails at `pcm_dshare.c:787` ("destination channel specified in bindings is already used") and goes to `_err`. There it calls `snd_pcm_direct_semaphore_discard()` without checking for other users. That is `semctl(semid, 0, IPC_RMID)`: the semaphore is gone for every process. Confirmed in the public source and in the disassembly of the car's `libasound.so.2.0.0` (`semctl` call at `0x7ab80`).
- BMW's player later closes its own `dshare` PCM. `semop()` fails, its lock counter stays 0, and `snd_pcm_direct_semaphore_final()` calls `abort()`. This is the backtrace that the reporter posted in #51 on 2026-12-24.
- The `pcm_dshare.c:787` line is in the logs of all four crashes that we have (two in our car, two from reporters) and in none of our 0.4.x sessions that did not crash. `docs/CAR_VISIT.md` mentions it in early visits as well.
- In our last crash (2026-12-23 15:26:49 UTC, with `eb7d425`) `carplayd` made one failed open attempt (2 channels, then 1) and never got the device. The head unit still restarted. So the failed attempt alone is enough.

Still open: nobody has watched the semaphore disappear in a running car, and it is unknown who sends `MediaManagementServer` the signal that makes it abort.

**What the branch does today.**
- `f35a7ba`: on the iPhone's `disableBluetooth`, asks once per session for `BtApplDevDisconnectAllReq`. BMW's player then lets go before we open. In the one car run with it the first open succeeded and nothing crashed for 95 s; a driving mode change (task 2) ended that run. It is a race: in other logs `disableBluetooth` came only 410 to 632 ms before the route request. It also drops a call over the car's Bluetooth and a second phone. Whether that is acceptable is the owner's decision.
- `eb7d425`: waits for the route after the first failed open. That is too late: the first failure has already removed the semaphore.
- `bb5096e`, `4820bf6`: asked to drop the music link only. The firmware refuses that request. `f35a7ba` replaced it.

**Do.** In `src/platform/evo_audio.cpp`, make sure that `snd_pcm_open()` is never called on a `dshare` device whose channel another process holds. Directions to weigh:
- Hold back the *first* open until vMOST route `0x315` is granted and the Bluetooth player's connection `0x0c7` is gone. Check that "granted" really comes after BMW's player has closed the PCM. `audio_source` logs the connections.
- Check the channel mask in the shared memory segment (key 1024) before opening. This is precise but depends on alsa-lib's private struct layout.
- Look at every path that opens a PCM: the 2-channel then 1-channel attempt, the fallback devices (`plug:7ch`), `carplay_alt`, and the microphone if it is a shared device. Each failed open does the same damage.

If the open can no longer fail, check whether the Bluetooth drop is still needed. Removing it would remove its side effects.

**Done when:** a host test shows that no open is attempted while the channel is held; and in the car, Bluetooth music followed by CarPlay runs 15 minutes with no restart, no new `core.NmePlayback` or `core.MediaManagement`, and no `pcm_dshare.c:787` in `carplayd.log`.

## Task 2: iDrive died on a driving mode change (blocks the release)

**Symptom.** 2026-12-23, once: CarPlay on screen, engine running, one press from Normal to Eco. `HmiMain3D` was gone within about 4 s and the head unit restarted. No core dump. BMW's media processes were still running, so this is not task 1.

**Suspected, not proven:** the voice key hook for #32 (`04c981b`, `06a4586`). It added and removed iDrive's voice listeners from callback threads during the mode change. For it: dozens of earlier mode changes without a working hook did not crash. Against it: about 8 attach/detach cycles in the same boot did no harm.

**In the branch, never run in a car:** `e8e6ed4`. One listener of our own is registered at `onInit`; iDrive's two listeners change only inside a short press of the voice key, on iDrive's own thread.

**Second suspect:** `readDriveModePopup()` calls `CPluginInstanceCacheTLS::request<IDevCarFES>()` from a callback thread, and that BMW function can reach `abort()`. It survived earlier mode changes. Moving the call into `appOnInit` was considered and rejected, because a wait there could keep iDrive from starting.

**Do.** Review `e8e6ed4` in `src/hmi/entry_carplay_app.cpp` for threading and shutdown order. Then it needs the car test below.

**Reading a crash:** if the last line in `app.log` is `drive mode A -> B`, suspect the popup read. If `CarPlay makes room for iDrive's popup` follows, the popup read returned; look elsewhere.

**Done when:** in the car, `voice_key: ready` is logged; a short voice key press on CarPlay opens Siri only; one driving mode change followed by 30 s without input does not restart iDrive; the voice key on an iDrive screen opens iDrive's own dialog.

An earlier restart on the same day (15:55 UTC) had the same signature without a mode change. Its cause is unknown.

## Task 3: #32, the voice key starts Siri and BMW's assistant together

Same code as task 2. The hook in v0.4.2 never became active, in our car or in the reporters'. It is active now, and in our car Siri alone opens. BMW's own assistant does not run in our car, so only the reporters can confirm the fix. Long press with "Car speakers" on (Siri closes after about a second) is not explained by a test yet.

**Done when:** task 2 has passed and a reporter confirms short and long press in both audio modes.

## Task 4: #24, CarPlay does not return after a second call

`9f7e9c4`: iDrive's call screen (508) could stay up for the whole second call, because the plugin dropped the repeated screen number as a duplicate. `5e15e64`: takes the controller from the call screen at once and logs key presses.

The only car attempt was invalid: the phone was not on the car's Bluetooth, so screen 508 never opened.

**Done when:** "Car speakers" off, iPhone on the cable and connected to the car's Bluetooth, two calls in a row: CarPlay returns after both, and the controller answers, declines and hangs up correctly.

## Task 5: "Phone not connected" warning after the wheel's telephone key (#33)

`6f2355e` takes the screen back from iDrive's warning (screen 666). In the car it works sometimes: the warning came back several times within 20 s, and the plugin tried again each time. The key itself works (that fix is in the verified branch).

**Done when:** in three calls in a row the warning is gone within 2 s and does not return.

## Task 6: `carplayd` hangs when it is stopped right after a start

Seen once: no exit within 8 s, then SIGKILL. Very likely, not proven: the shutdown joins the thread that generates RSA keys (`prewarmHostMaterialAsync()` in `src/platform/lockdown_openssl.cpp`), which took 3.4 to 13.8 s in other runs. Not fixed. Make the key generation abortable.

**Done when:** a host test stops the daemon during key generation and it exits within 1 s.

## Task 7: noise at the start of a call

Only heard with "Car speakers" off and a wireless dongle: the other person heard a loud growl when the call began. Suspected: the dongle sends noise because we refuse the audio streams and give it no microphone. First repeat a call with "Car speakers" on with someone listening. No code yet.

## Smaller changes that wait for a confirmed result

| Commit | Change | What is missing |
|---|---|---|
| `6a8922d` | #12: MFi retry budget starts at the first transfer | The fault never occurred in our car |
| `c9b04e1` | #12: a failed autostart is tried again, up to twice | Same |
| `49d74e8` | #12: an early `requestUI` is ignored | Same |
| `634e68d` | Cluster navigation: countdown of the first step, guidance removed when the phone goes silent | A drive with guidance |

Also not checked in a car: reverse with parking sensors and back to D (#19; CarPlay did not come back within 24 s once), the controller during a call, CarPlay for more than 1 minute after the engine is switched off.

#49 (Next restarts the same Spotify track) has no fix. The verified branch logs every media key. Six presses in our car all changed the song. It needs the reporter's log from the new build.

## Build and test

- Host tests: `make test-host` (all must pass).
- ARM build and tests with the car's compiler generation: `docs/BUILD.md`, section 3. CI runs only for `main` and pull requests to it.
- The code must compile with GCC 4.7, `-std=gnu++0x -Wall -Wextra -Werror`.
- If the code uses one more D-Bus function, add it to both fakes: `tests/test_alps_spp.cpp` and `tests/test_carplay_daemon.cpp`. A missing one is a segfault in the test.

## Traps

- The plugin runs inside BMW's HMI process. A crash or a blocking lock there restarts or freezes the head unit. In a BMW callback use a try-lock or only set a flag.
- Firmware differs between cars. Take symbols, message ids and vtable slots from a binary or a log, check them at run time, and switch the feature off when they do not match.
- Send D-Bus requests with a reply and log the error. A request without a reply hid a refusal from us for days.
- `EntryCarPlay` and `libEntryCarPlay.so` on the car must be the same file.
- Public repository: keep BMW binaries, core dumps, car logs, recordings, MAC addresses, phone names and passwords out of commits, issues and PRs.

## Car test rules

- Parked in P, engine running outdoors or a charger connected. Low voltage is suspected in one loss of settings.
- Have the previous package at hand, and back up `/var/local/data/CarPlay` first.
- At most one test that may crash per visit. After a crash, save the logs first and do not repeat the test.
- A new `carplayd` needs only a CarPlay stop and start. A new plugin needs a head unit restart. The shutdown can take about 3 minutes and SSH drops meanwhile; that is normal.
- Logs: `/var/local/data/CarPlay/app.log` (plugin) and `carplayd.log` (daemon), in UTC, with "Keep logs" on. Core dumps: `/var/local/data/ResetMgr/CoreDump/<boot>/`. `core.pclDbusLoop` comes from an ordinary reboot.
- Until task 2 has passed: leave the driving mode alone while CarPlay is on screen. Until task 1 has passed: no Bluetooth music when CarPlay starts with "Car speakers" on, except in the test itself.
