# AlienPlanets Training Plan

*Written 2026-11-14 by Claude Fable 5.2. Second version, same day: the plan now starts from Terrain Diffusion
(`Goslin 2026`, arXiv 2512.08309) and changes one thing at a time. This file distills
[`conditioning-and-missing-middle-architecture.md`](conditioning-and-missing-middle-architecture.md) (Section 4, the
audit) and [`training-plain-further-feedback.md`](training-plain-further-feedback.md). Where this file and those two
disagree, this file is correct. No time in this file is a measurement.*

---

## 1. The question this plan answers

**Can the Terrain Diffusion method make a body that is not Earth, when PlanetLab supplies the coarse map?**

A "yes" on one body (the Moon) makes the larger design worth the work. A "no" tells us which part fails, before we
build that design. All other subjects (two octaves, style vectors, physical state channels, seasons) wait for this
answer.

## 2. Rules

1. **Start from the released pipeline. Change one thing for each run.**
2. **Each change has a gate that can fail.** A change that does not pass does not stay.
3. **Do not train from scratch** until fine-tuning is shown to be insufficient. The author of the code calls it
   "not recommended", and it costs two weeks on a card of this class.
4. **Each conditioning input must come from data that PlanetLab can supply at inference.**
5. **The audit fixes are later experiments, not prerequisites.** The released pipeline works on Earth with its
   signed-sqrt transform and its Laplacian step. Test a fix against that baseline, alone.

## 3. What Terrain Diffusion gives us

*From the repository README, `TRAINING.md` and `LICENSE`, read 2026-11-14.*

| Item | Fact |
| :--- | :--- |
| Code | `github.com/xandergos/terrain-diffusion`, MIT license. |
| Weights | On Hugging Face: `xandergos/terrain-diffusion-90m` (90 m/px, coarse 23 km) and `terrain-diffusion-30m` (30 m/px, coarse 7.7 km). The license of the weights is not stated. |
| Stages | Coarse model (23 km), core latent model (512 x 512 at 90 m), consistency decoder, autoencoder. |
| Own coarse input | A folder of GeoTIFFs: `heightmap.tif` (m), `temperature.tif` (deg C), `temperature_std.tif`, `precipitation.tif` (mm), `precipitation_cv.tif` (%). The `tiff-export` command refines them and upscales 256 times. `--snr` sets, for each input, how strongly the model follows it. A missing file becomes Perlin noise. |
| Training scripts | Present, for the dataset and for each stage. Sweeps are optional. |
| Fine-tuning | Not documented. The paper says that with the decoder reused, the base model fine-tunes in approximately one day (on an RTX 5090). |
| Memory | "All steps can be completed with 24GB". The autoencoder needs 18 GB. Our cards have 16 GB. |

Not known, and to find out in Step 1:

- If the Hugging Face files include the autoencoder *encoder*. Inference does not use it. Fine-tuning does.
- The projection and grid size that `tiff-export` expects.
- The memory that inference uses.

## 4. Materials

### 4.1 Hardware

*From the question in the feedback file. Correct this table if it is wrong.*

| Machine | Job |
| :--- | :--- |
| RTX 5080 (16 GB) | Fine-tune runs. |
| RTX 4080 (16 GB) | Inference tests, then a second fine-tune run in parallel. |
| RX 6900 XT (no CUDA) | Dataset preparation, synthetic patches in compute shaders, engine tests. |
| RTX 2070-class (CUDA) | Sampling and spectra from checkpoints while the other cards train. |

One independent run on each machine. No distributed training across the network.

### 4.2 Data

| Body | Product | Use |
| :--- | :--- | :--- |
| Earth | The dataset that the repository scripts build (`MERIT` 90 m, `ETOPO`, `WorldClim`) | The baseline, and the Earth half of each fine-tune. |
| Moon | `SLDEM2015` at 512 ppd (59 m), resampled to 90 m, latitude within 60 degrees | The first body that is not Earth. |
| Mars | Not in the first runs | The global DEM is 200 m, which is coarser than the 90 m model. It comes in at Step 6. |

### 4.3 Software to write

1. An exporter from PlanetLab to the five GeoTIFFs.
2. A Moon tile builder in the dataset format of the repository (2048 x 2048, equal area, 90 m).
3. An evaluation script: radially averaged power spectrum, slope histogram, crater count on a sample, nearest
   training crop.
4. A fine-tune entry point: load the released weights, widen the conditioning input (Step 4), train.
5. A checkpoint watcher for the 2070-class card.

### 4.4 Licenses and permissions

- **Weights:** the license is not stated. This is no obstacle to research. Before any release that contains weights
  derived from them, ask the author in writing.
- **`MERIT DEM`:** I believe it has a non-commercial option and an ODbL option. Read it before a release.
- **`SLDEM2015`:** a NASA product, open as far as I know. Read the Kaguya terms, because it contains Kaguya data.
- **Gaea 2:** not permitted as a source of training data (EULA 1.3.1 and 1.3.4).

## 5. Steps

Each step has a gate. Do not start the next step until the gate passes or the failure is understood.

### Step 1. Run the released model (no training, one day)

- Do: install the repository. Generate a region with the 90 m weights and no input. Record the memory in use and the
  time for each tile on the 4080. List the files in the Hugging Face repository.
- Gate: output that agrees with the paper figures. A list of the stages for which we have weights.
- Pitfall: if the encoder is absent, Steps 3 and 4 need a trained autoencoder (153,600 steps, 18 GB at the batch size
  of the paper). Ask the author for the encoder first.

### Step 2. PlanetLab drives the model, Earth-like planet (no training)

- Do: export a PlanetLab planet to the five GeoTIFFs. Run `tiff-export`. Sweep `--snr` for the height input.
- Verify: blur the output to 23 km and compare it with the PlanetLab map. Look at the result in the engine.
- Pitfalls:
  - A PlanetLab map is smoother than a real map at 23 km. The coarse model exists to repair this. A low `snr` lets
    it repair more, and it also lets it move the continents.
  - A river from PlanetLab has no input channel here. The valleys will not follow it. Record how bad this is; it is
    the argument for a river input later.
- Gate: the author accepts the look, and the output follows the PlanetLab relief. This is the proof that the
  three-band design works at all.

### Step 3. Two baselines on the Moon (no training)

- **3a. Reconstruction.** Encode real Moon tiles with the autoencoder, and decode them with the consistency decoder.
  Compare the spectra and the crater rims with the originals.
  - This tells us if the decoder must be fine-tuned, or only the core model.
- **3b. Zero-shot.** Make the coarse inputs from the real Moon (height at 23 km, climate files absent). Run the
  released pipeline.
  - Expected: valleys and ridges where the Moon has craters. Keep these images. They are the "before" for Step 4.
- Pitfall: lunar heights are relative to a sphere, not to a sea level. The signed-sqrt transform puts its steep
  point at height zero, and the model learned coastlines there. Look for a false shoreline at the zero contour. If
  it is there, add an offset to the lunar heights so that no tile crosses zero, and say so in Section 7.

### Step 4. Fine-tune the core model on Earth and the Moon (the first training)

- Do:
  - Build Moon tiles and their latents.
  - Add one conditioning scalar: `airless` (0 for Earth, 1 for the Moon). Widen the conditioning layer by one input,
    with the new weights at zero, so that the model starts equal to the released model.
  - For Moon tiles, fill the four climate inputs with Gaussian noise, as the paper does for the ocean.
  - Train on a mixture of half Earth and half Moon. Keep the decoder as released, unless 3a failed.
- Estimate: one to two days on the 5080. The paper gives one day on a 5090.
- Pitfalls:
  - **Memory.** The paper batch (48, at 192 channels) was sized for 24 GB. Use a smaller batch with gradient
    accumulation, and measure.
  - **Forgetting.** A fine-tune on the Moon only will damage Earth. Keep Earth in each batch, and check Earth at each
    evaluation.
  - **Memorization.** The Moon is small: approximately 3,600 patches of 512 x 512 at 200 m, more at 90 m. Hold out
    complete regions. Compare samples with their nearest training crops.
  - **Guidance.** The released pipeline uses AutoGuidance with a second, smaller model. Sample the fine-tuned model
    without guidance first. Fine-tune the guide model only if the quality needs it.
  - **The consistency model.** The released core model is distilled. Fine-tune the diffusion model if its weights
    are released; if only the distilled model is, the distillation step must be repeated (25,600 steps).
- Gate, on held-out lunar regions:
  - With `airless = 1` and a lunar coarse map: craters with rims, mare plains that stay flat, and a power spectrum
    that agrees with real tiles.
  - With `airless = 0`: Earth output that the fine-tune did not make worse.
  - With `airless = 1` and a PlanetLab coarse map of an invented airless body: plausible cratered terrain. **This
    is the result that the plan exists for.**

### Step 5. Fine-tune the other stages, only where a test showed the need

- The decoder, if 3a showed bad crater rims.
- The coarse model, if the lunar coarse maps come out Earth-like. The repository calls it "tiny", and documents
  how to retrain it.

### Step 6. Iterate, one change for each run

Each line is one fine-tune and one gate. The order is by value for the cost.

| Change | Gate |
| :--- | :--- |
| `airless` becomes continuous regime scalars (`g`, `I_crater`, `I_fluv`), with synthetic patches that vary them | A sweep of one scalar changes one property smoothly. Expect a failure before the synthetic patches exist: the scalars are constant for each body. |
| A river input (`Q_river` from the coarse grid only) | A river line on a flat base makes a valley on that line. |
| Mars, from CTX mosaics reduced to 90 m | Dunes and layered scarps on held-out regions. |
| Stylized synthetic classes from our own generators (`NoiseGraph`) | The class appears on a PlanetLab base, and blends with its neighbors. |
| The 30 m weights as a finer level | To be designed. The released 30 m model is a separate pipeline, not a level below the 90 m model. |
| The audit fixes (residual in linear meters, back-projection) | Each one against the baseline, alone. Keep a fix only if the spectrum at the seam or the mean height gets better. |
| The style vector `tau` | With all other inputs fixed, a change of `tau` changes the hypsometry. |

## 6. Not in this plan

- Training from scratch, and the custom two-octave pyramid. The architecture note keeps that design. It becomes
  relevant if fine-tuning reaches a limit.
- Fourier loss mask and pixel-size embedding.
- Physical state channels 1 to 5 and the seasonal layers as model outputs. These are shader math on the generated
  height, and they can be developed now on real tiles.
- The DINOv2 adapter.

## 7. Measured numbers

*Empty. Add the memory and time for each tile (Step 1), the steps per second for each card, and the result of each
gate with its date.*
