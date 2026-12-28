module SolverBicgScalars;
import LodestoneBuffers;

// 10-slot BiCGStab scalar state machine (van der Vorst 1992) stored in a 16-float buffer.
// Slot layout matches PlanetContinuumSphere:
//   0: rho, 1: alpha, 2: omega, 3: rho_new = (r0, r), 4: (r0, v),
//   5: (t, s), 6: (t, t), 7: (r, r), 8: (b, b), 9: beta.

public static const uint k_BicgSlotRho = 0u;
public static const uint k_BicgSlotAlpha = 1u;
public static const uint k_BicgSlotOmega = 2u;
public static const uint k_BicgSlotRhoNew = 3u;
public static const uint k_BicgSlotR0V = 4u;
public static const uint k_BicgSlotTS = 5u;
public static const uint k_BicgSlotTT = 6u;
public static const uint k_BicgSlotRR = 7u;
public static const uint k_BicgSlotBB = 8u;
public static const uint k_BicgSlotBeta = 9u;
public static const uint k_BicgScalarCount = 16u;

public static const uint k_BicgModeInit = 0u;
public static const uint k_BicgModeBetaRho = 1u;
public static const uint k_BicgModeAlpha = 2u;
public static const uint k_BicgModeOmega = 3u;
public static const uint k_BicgModeCopyRRToRhoNew = 4u;

public static const float k_BicgTinyEps = 1e-30f;

public float SolverSafeDivide(float num, float den)
{
    const float mag = max(abs(den), k_BicgTinyEps);
    return num / ((den < 0.0f) ? -mag : mag);
}

// Updates BiCGStab scalars in place for mode 0..3 (run with numthreads(1, 1, 1)).
public void SolverUpdateBicgScalars(ReadWriteBuffer<float> scalars, uint mode)
{
    switch (mode)
    {
    case k_BicgModeInit:
        scalars[k_BicgSlotRho] = 1.0f;
        scalars[k_BicgSlotAlpha] = 1.0f;
        scalars[k_BicgSlotOmega] = 1.0f;
        scalars[k_BicgSlotBeta] = 0.0f;
        break;
    case k_BicgModeBetaRho:
    {
        const float rr = scalars[k_BicgSlotRR];
        const float bb = max(scalars[k_BicgSlotBB], k_BicgTinyEps);

        if (rr <= 1e-14f * bb || abs(scalars[k_BicgSlotRhoNew]) <= k_BicgTinyEps)
        {
            scalars[k_BicgSlotBeta] = 0.0f;
            scalars[k_BicgSlotRho] = 0.0f;
        }
        else
        {
            scalars[k_BicgSlotBeta] = SolverSafeDivide(scalars[k_BicgSlotRhoNew], scalars[k_BicgSlotRho])
                * SolverSafeDivide(scalars[k_BicgSlotAlpha], scalars[k_BicgSlotOmega]);
            scalars[k_BicgSlotRho] = scalars[k_BicgSlotRhoNew];
        }

        break;
    }
    case k_BicgModeAlpha:
    {
        const float rr = scalars[k_BicgSlotRR];
        const float bb = max(scalars[k_BicgSlotBB], k_BicgTinyEps);
        const float r0v = scalars[k_BicgSlotR0V];

        if (rr <= 1e-14f * bb || abs(r0v) <= k_BicgTinyEps)
        {
            scalars[k_BicgSlotAlpha] = 0.0f;
        }
        else
        {
            scalars[k_BicgSlotAlpha] = SolverSafeDivide(scalars[k_BicgSlotRho], r0v);
        }

        break;
    }
    case k_BicgModeCopyRRToRhoNew:
        scalars[k_BicgSlotRhoNew] = scalars[k_BicgSlotRR];
        break;
    case k_BicgModeOmega:
    default:
    {
        const float rr = scalars[k_BicgSlotRR];
        const float bb = max(scalars[k_BicgSlotBB], k_BicgTinyEps);
        const float tt = scalars[k_BicgSlotTT];

        if (rr <= 1e-14f * bb || abs(tt) <= k_BicgTinyEps)
        {
            scalars[k_BicgSlotOmega] = 0.0f;
        }
        else
        {
            scalars[k_BicgSlotOmega] = SolverSafeDivide(scalars[k_BicgSlotTS], tt);
        }

        break;
    }
    }
}
