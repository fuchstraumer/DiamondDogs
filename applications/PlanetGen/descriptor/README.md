# Planet descriptor (`planet_descriptor`)

One JSON file describes one solid world: its star, orbit, body, crust, water, air and art dials. The library reads the file, checks it, and computes the constants that the programs use. It links `foundation` only.

**One file for the whole pipeline.** You name the file once, for the tectonics (`PlanetContinuumSphere --planet=<file>`). Each stage stores a copy of the whole descriptor for the next one, under `planet` in its JSON file:

| Stage | Reads the planet from | Stores it in |
|---|---|---|
| Tectonics | `--planet=<file>` | `raw_frames.json` |
| Patch tool | `raw_frames.json` | `patch_meta.json` |
| Erosion | `patch_meta.json` | |

`LoadRecordedPlanet` reads the copy. A run or a patch without a copy is Earth. The climate and the viewer still have the numbers of Earth in their code.

| File | Contents |
|---|---|
| `Units.hpp` | The units of each dimension, `Quantity`, and `InBaseUnit` |
| `PlanetDescriptor.hpp` | The struct behind the file. Its default is Earth |
| `*.reflect.hpp` | Names, limits and short explanations, for the reader and for an editor |
| `DescriptorFile.hpp` | Read, check and write a file |
| `PlanetConstants.hpp` | What the programs read: plain numbers, each in one fixed unit |
| `worlds/earth.json` | Every field, with the values of Earth |
| `worlds/our_planet.json` | Only what differs from Earth |
| `worlds/earthlike.json` | Every control at 0.5 |

## Rules of the file

- **A quantity has a value and units:** `"Radius": { "value": 6371, "units": "km" }`. Both are necessary.
- **Pure numbers are plain:** shares, ratios, scales, the seed.
- **An absent field is Earth.** `DescriptorResult::EarthFields` lists them, so a program can print them.
- **The reader refuses** unknown fields, units of another dimension, values outside the limits, and contradictions (a crust heavier than the mantle). It reports every problem at once.
- **Causes only.** Gravity, temperature and rain are results, so they are not fields.
- **Art dials multiply the physical result.** 1 means "no change".
- **Controls set the character of the tectonics**, each 0 to 1 with 0.5 like Earth: `Land`, `Relief`, `Patchwork`, `Volcanoes`, `Dryness`. When a file sets one, the others count as 0.5. When it sets none, the tectonics use their own settings. A field that the file names (`Crust.ContinentShare`, `Water.Water`, `Art.HotspotScale`, `Art.HotspotFrequency`, `Art.FloodBasaltScale`) wins over a control. `continuum/README.md` has the settings behind each control.
- A gas giant has no descriptor. Its moons name it as `Host`.

| Dimension | Units | Base unit |
|---|---|---|
| Length | `m`, `km`, `earth_radius` | m |
| Mass | `kg`, `earth_mass`, `earth_ocean` | kg |
| Time | `s`, `h`, `d`, `yr`, `My`, `Gy` | s |
| Angle | `deg`, `rad` | deg |
| Temperature | `K` | K |
| Heat flux | `W/m2`, `mW/m2` | W/m2 |
| Pressure | `Pa`, `hPa`, `bar`, `atm` | Pa |
| Density | `kg/m3`, `g/cm3` | kg/m3 |
| Molar mass | `g/mol` | g/mol |

To add a unit: one enum value and one `ScaleOf` case in `Units.hpp`, and one name in `Units.reflect.hpp`.

## How the constants follow

Each derived value is scaled from its value on Earth, so that Earth gives the exact numbers that the programs have today. M, R, p and m are the mass, radius, pressure and molar mass of the air, divided by those of Earth.

| Constant | Rule |
|---|---|
| Gravity | 9.81 M / R² |
| Spin rate | 7.292115e-5 × Earth's rotation time / rotation time |
| Air density | 1.225 p m, at 288.15 K |
| Heat capacity of the air | 1004 / m |
| Water to air mass ratio | 0.622 / m |
| Scale height | 8.43 / (m g), g in Earth gravities, at 288.15 K |
| Lapse rate | 6.5 g m |
| Freezing point of the sea | -1.8 × salinity / 0.035 |
| Density of the sea | 1000 + 25 × salinity / 0.035 |
| Volume of the water | mass / density of the sea; the tectonics keep it constant |
| Buoyancy of the crust | 1 - crust density / mantle density |

Limits of these rules:

- The heat capacity assumes a gas of two-atom molecules, such as nitrogen. For carbon dioxide it is about 20 % too low, and the lapse rate is too high by the same share.
- Air density and scale height do not know the temperature of the world.
- The freezing point is right for sea water. Strong brine freezes at a lower temperature than the rule gives.

## Notes for the fields

- **`Spin`:** a moon that is locked to its planet still has sunrise, so it is not `LockedToStar`. A world that is locked to its star turns once per year, and `Rotation` is not used.
- **`ExtraGreenhouse`:** the climate option `--greenhouse-a` is 203.3 minus this value.
- **`CarbonDioxide`, `Methane`, `StratosphericAerosolTau`, `MarineSulfateAlbedoDelta`:** inputs for the new climate model.
- **`ElasticThickness`:** 40 km is the value of the erosion program. The tectonics program has 0 (off) when no option sets it.
- **`Regime`:** `FromHeat` is the goal. No rule for it exists yet.

## For an editor

Every quantity has the type name `planet.Quantity`, so one drawer covers all of them. `Unit` and `Range` in the field metadata are in the base unit. Call `FindDescriptorIssues` after an edit, because it makes the same checks as the file reader.
