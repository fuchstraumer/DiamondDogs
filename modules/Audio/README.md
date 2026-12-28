# Audio

Sound output for the engine (namespace `audio`), on [miniaudio](../../third_party/miniaudio/README.md) by David Reid. It
depends on `foundation` only, and no public header includes miniaudio.

It plays sound files on a fixed pool of 64 voices. OceanFft uses it for its water and wind layers
(`--ambiance=<file>`, `--ambiance-wind=<file>`).

| File | Holds |
|---|---|
| `include/AudioSystem.hpp` | `AudioSystem`: start, stop, load, play, gains, ended voices, status, and `Render` for headless use. |
| `src/VoicePool.*` | The audio thread's side: the commands, the 64 miniaudio sounds, and how a voice is reused. |
| `src/SoundClip.*` | Decodes a WAV, FLAC or MP3 file to 32-bit float at the engine rate. |
| `foundation/include/containers/SpscRing.hpp` | The queue between the two threads. |

## How a sound plays

1. `LoadSound` maps the file, decodes all of it, and converts it to the engine's rate and channels. Nothing resamples
   while it plays. It blocks, and it also works while other sounds play.
2. `Play` takes a free voice and pushes a command with the clip's address into the command ring.
3. The audio thread reads the ring at the start of its next block, points the voice at the clip and starts it.
4. When the voice ends (its clip ended, or a stop finished its fade), the audio thread pushes an event.
5. `CollectEndedVoices` reads the events once per frame, returns the ids, and frees the voices.

Gain changes fade over 20 ms. `Play` and `StopVoice` take their own fade times.

A `VoiceId` is an index and a generation. The generation changes when the frame thread frees the voice, so an old id gives
`StaleVoice` and cannot touch the next sound on that voice. The audio thread needs no generation: the frame thread does
not use a voice again before it has read its end, and the ring keeps the order.

## Threads

```
frame thread   -- AudioCommand, 256 slots -->  audio thread (miniaudio's device thread)
               <-- VoiceEndedEvent, 64 slots --
```

| Thread | Does |
|---|---|
| Frame thread | Every member function of `AudioSystem`. It owns the clips and the list of free voices. |
| Audio thread | `RenderBlock`: applies the commands, mixes one block, reports the ended voices. It owns the voices. |
| miniaudio's WASAPI command thread, and Windows' notification thread | Device creation, and the move to a new default device. |

With headless output, the thread that calls `Render` is the audio thread.

- **The audio thread never waits, locks, allocates or logs.**
- **A full command ring refuses the command** (`CommandRingFull`) and counts it. A caller that must succeed sends it again in
  a later frame. A refused `Play` keeps no voice.
- **The event ring cannot fill.** It has one slot per voice, and a voice has at most one unread end.
- **A clip does not change after its load**, and stays in memory until `Stop` has ended the audio thread.
- **No attach, detach or uninit of a node while the output runs.** Those take spinlocks, and a detach waits for the audio
  thread. All voices exist and stay attached from `Start` to `Stop`.

`AudioSystem` accepts calls from one thread. If many systems need to play sounds, a queue with many writers belongs in front
of it, with one owner that turns their messages into these calls.

### Reuse of a miniaudio sound

A stopped `ma_sound` keeps state of its last sound. `VoicePool::playVoice` clears each item, and some have no public call, so
it writes miniaudio's fields. Check them when miniaudio is updated; `ReusedVoiceKeepsNothingOfItsLastSound` covers all four.

| State | Without the reset |
|---|---|
| Up to one block of decoded samples in `pProcessingCache` | A piece of the old sound plays first |
| The last gain in `volumeGainer` | The new sound fades from the old gain |
| The fade level, and a fade that is set but not applied | A play and a stop in one block sound at the old level |
| The stop time | The new sound ends at once |

`ma_engine`'s `onProcess` hook runs after a block, so it cannot apply commands before one. We use `dataCallback`.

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

`audio_tests` needs no device and plays nothing. It covers sample-exact loops at three block sizes, one-shots, fades,
voice reuse, the master gain, a full pool and a full ring, no allocation while rendering, a 24-bit 96 kHz file, bad files,
restart, and 20,000 voices while a second thread renders.

One test opens the real output, at gain 0, so it is silent. It runs only when asked for:

```
audio_tests --gtest_also_run_disabled_tests --gtest_filter=*RealDevice*
```

A change of the default device while sound plays has no test.
