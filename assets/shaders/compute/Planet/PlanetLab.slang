module PlanetLab;
import LodestoneAttributes;
import LodestoneShims;
import NoiseBases;
import NoiseFractal;
import NoiseRules;
import NoiseCellular;

// Core: bindings, subgroup ops, data types, grids, tiles, and plate kinematics
__include Core.Bindings;
__include Core.SubgroupOps;
__include Core.Types;
__include Core.HEALPix;
__include Core.Tiles;
__include Core.Owners;
__include Core.LiveCells;
__include Core.MovePlates;
__include Core.TorqueSums;
__include Core.QpSolver;

// Boundaries: ocean polarity, motion classification, spreading, and subduction
__include Boundaries.OceanPolarity;
__include Boundaries.Classify;
__include Boundaries.EdgeChains;
__include Boundaries.Spreading;
__include Boundaries.Subduction;

// Collision: continental collision, terrane docking, BKE CCL, orogeny surge, and shard absorption
__include Collision.Detect;
__include Collision.SutureBlunt;
__include Collision.TerraneCcl;
__include Collision.TerraneTransfer;
__include Collision.OrogenySurge;
__include Collision.ShardCcl;
__include Collision.ShardTransfer;

// Surface: subduction front indexing, uplift, mantle plumes, and erosion
__include Surface.FrontIndex;
__include Surface.FrontJfa;
__include Surface.Uplift;
__include Surface.Plumes;
__include Surface.Erosion;

// Rift: passive-margin scan, rift decision, and plate split
__include Rift.PassiveMargins;
__include Rift.DecideRift;
__include Rift.SplitPlate;

// Visual: map projections, palettes, map rendering, and GPU telemetry
__include Visual.Projections;
__include Visual.Palettes;
__include Visual.RenderMap;
__include Visual.Telemetry;
