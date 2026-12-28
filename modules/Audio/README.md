# Audio

Sound output for the engine (namespace `audio`), on [miniaudio](../../third_party/miniaudio/README.md) by David Reid. It
depends on `foundation` only, and no public header includes miniaudio.

Today it plays one looping file. OceanFft uses it with `--ambiance=<file>`.

| File | Holds |
|---|---|
| `include/AudioSystem.hpp` | `AudioSystem`: start, stop, volume, status, and `Render` for headless use. |
| `include/AudioSettings.hpp`, `.reflect.hpp` | The switch and the volume in dB. OceanFft's tools expose them as `audio.settings`. |
| `src/SoundClip.*` | Decodes a WAV, FLAC or MP3 file to 32-bit float at the engine rate. |

## How the loop plays

1. `Start` maps the file, decodes all of it, and converts it to 48 kHz stereo. The loop then runs at the engine rate, and
   nothing resamples while it plays.
2. It attaches one `ma_sound` to the engine, and only then starts the device.
3. `Apply` runs once per frame and stores the volume. The audio thread fades to it over 20 ms.

"Off" is a volume of 0, so it fades and cannot click. The loop keeps its place.

**miniaudio does not fade the first volume change of a sound.** `startLoop` spends that change on one silent block before
the device starts. Without it, the first move of the volume slider clicks.

## Threads

| Thread | Does |
|---|---|
| Frame thread | Every member function of `AudioSystem`. |
| miniaudio's device thread | Pulls blocks: reads the clip, applies the volume, writes to WASAPI. |
| miniaudio's WASAPI command thread, and Windows' notification thread | Device creation, and the move to a new default device. |

The frame thread and the device thread share atomics only: the volume and miniaudio's node state. The clip does not
change while the device runs.

**Rule: no attach, detach or uninit of a node while the device runs.** Those take spinlocks, and a detach waits for the
audio thread.

### Locks inside miniaudio

We add none. These are the ones in our build (0.11.26, WASAPI, no resource manager):

| Lock | Taken by | While sound plays |
|---|---|---|
| `startStopLock` (mutex), with start and stop events | Device start and stop | Only when the default device changes |
| `rerouteLock` (mutex) | Device start and stop, and the notification thread | Only when the default device changes |
| WASAPI `commandLock` (mutex) and semaphore | Creation and release of the audio client | Only when the default device changes |
| Context enumeration and info locks (mutexes) | Device queries | No |
| Log lock (mutex) | Each log message | Only on a device change or an error |
| Node bus spinlocks | Attach, detach, uninit | No |

`MA_NO_RESOURCE_MANAGER` removes the job thread, its queue and their locks. A later step that streams files brings them
back.

## Allocation

miniaudio is C, so `foundation`'s replacement of `new` and `delete` does not reach it. `AudioSystem` gives it callbacks
that use mimalloc and count. `AudioStatus::BackendAllocationCount` must not change while blocks render.

## Tests

`audio_tests` needs no device and plays nothing: the loop is sample-exact at three block sizes, volume changes fade,
rendering does not allocate, a 24-bit 96 kHz file converts to 48 kHz, bad files are refused, and start works again after
stop. The WASAPI path has no automatic test.
