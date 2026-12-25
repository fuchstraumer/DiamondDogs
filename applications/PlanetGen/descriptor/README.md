# Planet descriptor (draft)

`PlanetDescriptor.hpp` describes one solid world with a small set of physical causes. One JSON file holds one world.
No program reads it yet, and it is not in the build.

## Rules

- **Causes only.** Temperature, rain and gravity are results, so they are not fields.
- **Real units.** The unit is in the field name.
- **Art dials multiply the physical result.** 1 means "no change".
- **Every field is always there**, also when no program reads it yet. The table below says which ones are read.
- A world with no solid surface (a gas giant) has no descriptor. Its moons name it as `Host`.

## Fields and who can read them today

"Option" means that the program has a setting for it. "Constant" means that the value of Earth is fixed in the code.

| Group | Field | Climate | Continuum | Erosion, patch |
|---|---|---|---|---|
| Light | `FluxWPerM2` | option, 100 to 10000 | | |
| | `StarTemperatureK` | option, ice albedo only | | |
| Orbit | `YearDays`, `PerihelionDeg` | no option | | |
| | `Eccentricity`, `ObliquityDeg` | option | | |
| | `Spin`, `RotationHours` | option, 500 days at most | | |
| Body | `RadiusKm` | in the code, no option | constant | constant |
| | `MassEarths` (gravity) | constant | constant | constant |
| | `AgeMy`, `HeatFlowWPerM2`, the three ratios | | no | no |
| Crust | `Regime` | | moving plates only | |
| | `ContinentShare`, `ElasticThicknessKm`, `LowerCrustFlow` | | option | |
| Water | `WaterEarthOceans` | no: `--water-scale` scales evaporation | no | |
| | `SurfacePressurePa` | in the code, no option | | |
| | `MolarMassGPerMol` | no | | |
| | `ExtraGreenhouseWPerM2` | option, -76.7 to 163.3 | | |
| | `PlantRecycling` | option | | |
| Art | rain, storms, biomes | option | | |
| | hot spots, flood basalts | | option | |

## Notes

- **`Spin` has three cases.** A moon that is locked to its planet still has sunrise. It must not use `--tidal-lock`, which
  fixes the sun in the sky. Only `LockedToStar` does that.
- **Greenhouse:** `--greenhouse-a` = 203.3 - `ExtraGreenhouseWPerM2`. For a wanted mean temperature `T` in Celsius and an
  albedo of 0.3, start with `203.3 - (0.175 * FluxWPerM2 - 2.09 * T)`. Ice can still move the result far away from `T`.
- **Gravity and the Argand number:** at the same rock strength and drag, the Argand number rises with gravity. The options
  stop at 0.2, which is also the default, so a world with less gravity than Earth needs a lower limit.
- **`Regime`:** `FromHeat` is the goal. Until a rule for it exists, a file can name the regime directly.
