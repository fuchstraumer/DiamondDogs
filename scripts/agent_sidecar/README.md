# Agent sidecar: MCP for DiamondDogs

`diamond_dogs_mcp.py` is an MCP server over stdio. An agent speaks MCP to it, and it speaks JSON-RPC to the engine's
`agent::ToolServer` on 127.0.0.1. The official MCP Python SDK (the `mcp` package, version 2) handles the MCP side:
the handshake, the protocol versions, the schemas and the stdio transport. This file holds only the tools.

```text
agent <-> MCP over stdio <-> diamond_dogs_mcp.py <-> JSON-RPC over 127.0.0.1 <-> OceanFft --tool-port
```

## Setup

Install the SDK for the Python that runs the sidecar. On this machine that is `C:\Python315`, and the package is in the
user site-packages:

```bash
C:/Python315/python.exe -m pip install --user "mcp>=2,<3"
```

pip warns that the user `Scripts` folder is not on PATH. The sidecar does not need it: that folder holds only the SDK's
own command-line programs. The sidecar exits with a clear message when the SDK is missing.

Register the sidecar with an MCP client. Name the Python by its full path, so that the client starts the Python that has
the SDK. For Claude Code:

```bash
claude mcp add diamond-dogs -- C:/Python315/python.exe C:/SoftwareDev/DiamondDogs/scripts/agent_sidecar/diamond_dogs_mcp.py --executable C:/SoftwareDev/DiamondDogs/build/ninja-msvc/applications/OceanFft/Release/OceanFft.exe
```

- `--executable` is the engine that `engine_launch` starts. The `DIAMOND_DOGS_ENGINE` variable also sets it.
- `--port N` connects at startup to an engine that already runs with `--tool-port=N`.

## Tools

| Tool | What it does |
|---|---|
| `engine_launch` | Starts the engine with `--tool-port=0` and more arguments, reads the port from its output, and connects. |
| `engine_connect` | Connects to an engine that already runs. |
| `engine_status` | Returns the connection, the frame, the screen size, and the last lines of the engine's output. |
| `engine_stop` | Calls `app.quit`, so that the engine writes its captures, and waits for the exit. |
| `describe` | Compact index of all objects and commands when `path` is empty, or the schema for one path (nested structs and command replies collapse unless `full=true`). |
| `get`, `set` | Read or write a value by path, for example `ocean.sea.WindForce`. |
| `call` | Runs an engine command with arguments, for example `camera.lookat` or `debug.view`. |
| `wait_frames` | Returns after N frames, so that a change shows. |
| `capture_screen` | The final image, downsampled in linear light, returned as an image. |
| `capture_region` | One rectangle at full resolution, returned as an image. |
| `capture_pixel` | One pixel: linear BT.709, 8-bit sRGB, and the stored bytes. |
| `hold_time` | Pauses at an exact simulation time in repeatable mode, so that a capture is the same byte for byte each time. |
| `step_time` | Advances the paused sea by an exact step per frame, for N frames, in repeatable mode. |
| `capture_diff` | Compares two captures: identical or not, the largest and mean difference, the changed pixels and their box, and a heat map. |
| `capture_target` | Copies one intermediate image or buffer unchanged (the HDR scene, the G-buffer, depth, the opaque depth, the exposure). Returns the shape, the min, max, mean and NaN count of each channel, one texel on request, and a picture. |
| `gpu_timings` | The GPU time of every timer scope over the next N frames: median, mean, min and max in microseconds, in a table indented by nesting, with warnings when the times are not fit to compare. `include_samples` adds one sample per frame. |

The engine's own commands, which `call` runs: `camera.get`, `camera.set`, `camera.lookat`, `frame.info`, `frame.wait`,
`frame.pause`, `frame.time`, `frame.step`, `frame.repeatable`, `frame.timings`, `graph.explain`, `debug.view`,
`audio.play`, `app.quit`, and the four captures. The objects, which `get` and `set` reach: `ocean.settings`,
`ocean.sea` (the sea state), `ocean.exposure` (`Auto`, `Ev`, `Speed`), and `audio.settings`. `describe` returns a
compact index first; pass `path` (e.g. `ocean.exposure` or `camera.lookat`) for detailed ranges, units, and docs.

Useful engine arguments for `engine_launch`: `--window=WxH`, `--borderless` (the display's full size),
`--dt=SECONDS` (a fixed simulation step, so that runs repeat), `--validation=off` (for times to compare), and
`--paper-white=NITS`. If the engine exits before printing a tool port (for example on an unknown flag), `engine_launch`
fails immediately with the exit code and last log lines instead of waiting for the startup timeout.

## Behavior to know

- **Timeouts.** Each call waits 10 s by default; `wait_frames` and `gpu_timings` add 0.1 s per frame, and a capture
  waits 60 s. On a
  timeout the sidecar pings the engine. A ping that works means that the frames stopped: tool calls run only while frames
  render, and a minimized window renders none. The request stays queued, and it runs when frames start again.
- **One client.** The engine accepts one connection. `engine_connect` fails with a clear message when another client
  holds it.
- **Captures are files.** The engine writes PNGs to its `captures` folder, and the reply contains the absolute path. An
  inline image above 8 MiB is left out, with a note. Use a downsample or a region.
- **Paused is not static, unless it is repeatable.** `frame.pause` stops the simulation, but TAA still jitters by up to a
  pixel each frame, so two captures of a paused sea differ by up to 76 code values at edges, and auto exposure keeps
  adapting toward its target. `hold_time` and `step_time` turn on repeatable mode (`frame.repeatable`): TAA stops (no
  jitter and no resolve, so edges alias), and auto exposure reaches its target in one frame, exactly. A paused time then
  gives the same bytes whatever came before it: `check_engine.py` reaches time 10 by a jump and by 16 steps from 9.5,
  after a jump from 37.3, and compares.
- **Times are exact.** The compute shaders get the time as a 32-bit float, and every reply returns that float. The
  engine keeps the double that a tool sent, and N steps add to it in double, so N steps of `s` from `T` store the same
  float as `hold_time` with `T + N * s`. A time that the sea reached by running is only a float.
- **Foam is history.** `hold_time` rebuilds the persistent foam for the new time (the replay that "Rebuild foam" runs).
  The foam texture drifts with the wind. While the sea runs, the drift adds up each frame's step. When a tool sets the
  time (`hold_time`, and each frame of `step_time`), the drift is placed at `velocity x time` instead, so a jump and
  steps to one time sample the texture at the same offset. Before this, they did not, and a held time differed in a few
  lit pixels after steps (2026-11-09).
  `step_time` advances the foam step by step instead, so with foam on, a stepped frame and a held frame can differ.
  Foam is off by default.
- **A/B recipe.** `hold_time` T, `capture_screen` (keep its `Path`), change one thing, `hold_time` T again,
  `capture_screen`, then `capture_diff` with both paths. `identical: true` means that the change has no visible effect
  at T. `capture_diff` compares 8-bit PNGs, so a change below one code value does not show.
- **Raw targets.** `capture_target` copies at the end of a frame, after the composite. It writes three files next to
  each other in the engine's `captures` folder: `<name>.bin` (the stored values: rows top first, channels interleaved),
  `<name>.json` (the engine's reply: dtype, shape, channel names, what the target holds) and, for an image,
  `<name>.png` (a picture). The reply gives the numpy line that reads the `.bin`. The picture shows each channel as
  `clamp(value x scale + bias, 0, 1)` with no transfer curve, and the engine declares the scale and bias per target:
  normals as `n x 0.5 + 0.5`, motion x 50 around 0.5, depth and HDR color as they are. Read values from the `.bin`, not
  from the picture. A target capture takes a frame like any capture, so a capture of the screen and of a target at one
  held time come from two frames: hold the time first.
- **Auto exposure.** `ocean.exposure.Auto` on (the default): a GPU pass meters the scene each frame. It takes the mean
  of log2 of the AP1 luminance over every texel, with each log clamped to [-8, 4], adapts toward it at `Speed`, and
  writes `log2(0.18 / adapted) + Ev` for the composite. `capture_target exposure_ev` returns the exposure that the
  frame used, and `exposure_state` the metering. To compare with a fixed exposure, set `Auto` false and `Ev` to that
  float: the image is the same byte for byte.
- **GPU timings.** `gpu_timings` measures only frames from the call on: the engine notes the frame number when the
  request runs, and leaves out every timer block from an earlier frame, also the ones still in flight. So a `set` before
  the call is in every measured frame. For an A/B comparison: `gpu_timings`, change one thing, `gpu_timings` again, and
  compare the medians. The median resists the occasional slow frame; the max shows it.
  - **Which build.** Release has no timers (they are compiled out), and the call fails. A Debug build and the validation
    layer both change the times, and the warnings say so. Times to compare come from RelWithDebInfo, launched with
    `--validation=off`.
  - **A shared GPU.** A timestamp counts everything the GPU did between two points, also another process's work. With a
    game running, one scope (Specular AA) measured a 6.7 ms median and a 9 us minimum in the same 30 frames. Check that the GPU is idle
    (`nvidia-smi`) before a measurement. Nothing in the reply can tell.
  - **What a scope holds.** Each timestamp waits for every earlier command on its queue, so a scope also holds the
    barrier waits at its start. A scope opened more than once in a frame gives one sample, its total. `busy` is the sum of
    the top scopes per frame: how long the graphics queue worked. Work outside every scope is not in it.
- **Debug views go through the tonemapper.** `debug.view` changes what the final image shows, so the colors are not raw
  values. Use them to see where something happens.
- **Shutdown.** When the MCP client closes stdin, the sidecar stops an engine that it launched, and leaves an engine that
  it only connected to.
- **stdout carries only MCP.** Log lines go to stderr. While the SDK serves, it points the process's file descriptor 1 at
  stderr, so a stray `print` cannot corrupt the stream. On Windows the SDK ends each message with `\r\n`. A JSON parser
  reads the `\r` as whitespace, so clients accept it.
- **One engine thread.** The SDK can run tool calls at the same time. The engine connection takes one request at a time,
  so one thread owns it, and each tool hands its work to that thread (`EngineThread`). There is no lock.

## Investigation tickets for small models

A ticket gives a small model (Haiku) one question about the running engine, and the tool calls that answer it. The
model runs the calls and reports numbers and file paths. It does not explain, tune or fix. The planner (or a person)
reads the report and decides. A good ticket has an answer that a check can prove: identical or not, a number, a count.

Run the model with only the sidecar's tools, so that it cannot edit files or run a shell:

```bash
claude -p --model haiku --allowedTools "mcp__diamond-dogs__*" < ticket.md
```

### The template

```markdown
# Ticket: <the question, in one line>

## Question
<One question. The answer is yes or no, or numbers. Name what each answer means.>

## Rules
- Use only the diamond-dogs tools. Do not edit a file. Do not run a shell.
- Run the steps in order, one tool call at a time. Wait for each result before the next call.
- Do not add steps, and do not change a value that a step does not name.
- When a tool returns an error, stop. Report the step number and the whole error text.
- Do not explain a result, and do not guess a cause. Report what the tools returned.
- Call engine_stop at the end, also after an error.

## Steps
1. engine_launch with arguments [<--window=1280x720, and only the arguments that the question needs>].
2. <one tool call per step, with every argument written out>
...

## Report
<A fixed form, one line for each value, for example:>
- step 4 Path: <path>
- step 6 identical: <true or false>, changed pixels: <count>
- step 7 Auto Exposure median_us: <number>, or "absent"
- errors: <none, or the step and the error text>
```

### What a ticket must say, because the model will not know it

- **Hold the time before each capture** (`hold_time`). A paused sea is not static: TAA jitters and auto exposure
  adapts, so two captures without `hold_time` differ.
- **A PNG hides float differences.** `capture_diff` compares 8-bit PNGs. When the question is about values, ask for
  `capture_target` and its statistics, not a picture.
- **Timings need the right build.** Give the RelWithDebInfo executable and `--validation=off`. Release has no timers.
  Tell the model to report the warnings from `gpu_timings` word for word, and check yourself that the GPU is idle.
- **Name each value exactly.** Give the field path (`ocean.exposure.Ev`) and the value. A command argument has a type:
  `ssr` takes a number, and `ssr off` does nothing and reports no error.
- **One question per ticket.** Two questions give two half answers.

### A worked example

```markdown
# Ticket: does manual exposure at the metered EV give the same image, and what does metering cost?

## Question
At time 10, with auto exposure on, read the EV that the frame used. Then turn auto exposure off at that EV. Are the two
images identical? What is the GPU time of the Auto Exposure scope with auto exposure on, and is the scope present with
it off? Identical images mean that the manual path reproduces the metered frame.

## Rules
(the rules from the template)

## Steps
1. engine_launch with executable
   "C:/SoftwareDev/DiamondDogs/build/ninja-msvc/applications/OceanFft/RelWithDebInfo/OceanFft.exe" and arguments
   ["--window=1280x720", "--validation=off"].
2. hold_time with time 10.
3. capture_target with target "exposure_ev" and include_image false. Keep the min of channel 0 as EV.
4. capture_screen. Keep the Path as A.
5. gpu_timings with frames 120.
6. set path "ocean.exposure.Auto" value false.
7. set path "ocean.exposure.Ev" value EV (from step 3).
8. hold_time with time 10.
9. capture_screen. Keep the Path as B.
10. capture_diff with path_a A and path_b B, and include_image false.
11. gpu_timings with frames 120.
12. engine_stop.

## Report
- step 3 EV: <number>
- step 5 Auto Exposure median_us and max_us: <numbers>; busy median_us: <number>; warnings: <text or none>
- step 7 the value that set returned: <number>
- step 10 identical: <true or false>, changed pixels: <count>, largest difference: <number>
- step 11 Auto Exposure scope: <present or absent>; busy median_us: <number>
- errors: <none, or the step and the error text>
```

`check_engine.py checks` proves the expected answer: the images are identical, and the scope is absent after step 6.
A different answer is a regression, or a ticket error. Read the report before you trust it.

Haiku ran this ticket in 26 s on 2026-11-09 and gave the expected answer. Before the one-call rule, it sent steps 6
and 7 in parallel, and it added a one-line verdict above the report. Expect small deviations of that kind, and check
the report against the steps.

## Tests

| File | Needs | Proves |
|---|---|---|
| `test_sidecar.py` | The SDK, numpy, Pillow | Every tool's mapping and schema, `capture_diff` on known images, `capture_target` statistics, texel and picture on a known `.bin`, the `gpu_timings` table, warnings and limits, refusals, timeouts, stale replies, one request at a time to the engine, and the real stdio process, against a fake engine. The tests use the SDK's in-process client. `python -m unittest test_sidecar` |
| `check_engine.py ... checks` | The SDK, numpy, Pillow, a built OceanFft | The real engine through MCP. Two paused captures are identical, the raw `scene`, `foam_sss` and `motion_foam` of a held time are identical byte for byte 5 frames later and after steps from another history (a PNG hides differences below one code value), a region equals the crop of the full capture, the downsample equals a linear box average, pixels equal the PNG, a debug view off restores the image, a held time is identical by a jump and by steps, steps of 1/60 s land on the same float as a jump, a different time differs, and bad input is refused. Raw targets have their sizes, two raw captures agree, and the opaque depth is the far plane everywhere while the scene depth has water (OceanFft has no opaque producer). The GPU's mean log luminance equals numpy's, the metered EV maps it to 18% gray, the image at that EV set by hand is identical, and the compensation adds 1 EV. GPU timings: each scope's median, mean, min and max equal numpy's on its samples, no scope is shorter than the scopes nested in it, the busy time is the sum of the top scopes, the units are microseconds, and the Auto Exposure scope is in no measured frame after auto exposure turns off and in every one after it turns on (so frames from before the request are left out). In Release, the call fails. |
| `check_engine.py ... demo DIR` | The SDK, numpy, Pillow, a built OceanFft | Captures three sea states and three debug views, for a person to look at. |

`mcp_client.py` is the small MCP client that `check_engine.py` uses. It writes the JSON-RPC lines itself and does not
use the SDK, so it is a second, independent reading of the protocol. It starts the sidecar with its own Python, so run
`check_engine.py` with the Python that has the SDK.
