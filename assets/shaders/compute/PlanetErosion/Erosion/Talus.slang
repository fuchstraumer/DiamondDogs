implementing ErosionPatch;

// Computes symmetric talus transfer from cell A to lower neighbor B.
// Returns float2(bedrock_transfer, sediment_transfer), both >= 0.
// Bedrock steeper than tan_talus_A detaches from BedrockH[A] and deposits into SedimentH[B].
// Loose sediment steeper than tan_scree_A relaxes from SedimentH[A] into SedimentH[B].
internal float2 ComputeTalusTransfer(float h_a,
                                     float h_b,
                                     float sed_a,
                                     float tan_talus_a,
                                     float tan_scree_a,
                                     float dist_m,
                                     float relax)
{
    const float diff = h_a - h_b;

    if (diff <= 0.0)
    {
        return float2(0.0, 0.0);
    }

    // 1/8 per D8 neighbor guarantees no cell ever loses more than its excess or available sediment.
    const float w = 0.125 * relax;

    const float sedExcess = max(0.0, diff - (dist_m * tan_scree_a));
    const float sedMove = min(w * sedExcess, 0.125 * sed_a);

    // Bedrock fails only where the bedrock itself stands above the neighbour's ground. With the total height here, a
    // steep sediment pile detached the bedrock under it each step, and the bed sank kilometres below its pile.
    const float bedDiff = diff - sed_a;
    const float bedExcess = max(0.0, bedDiff - (dist_m * tan_talus_a));
    const float bedMove = w * bedExcess;

    return float2(bedMove, sedMove);
}

// Two-material mass-conserving gather talus pass (zero atomics, bit-identical edge symmetry).
[shader("compute")]
[numthreads(16, 16, 1)]
void ErosionTalusCS(uint3 tid : SV_DispatchThreadID)
{
    const uint x = tid.x;
    const uint y = tid.y;

    if (x >= Uniforms.Width || y >= Uniforms.Height)
    {
        return;
    }

    const uint idx = CellIndex(x, y, Uniforms.Width);
    float bed = BedrockSrcIn[idx];
    float sed = SedimentSrcIn[idx];
    float wear = WearHRW[idx];
    const float ice = IceHIn[idx];

    if (IsOceanCell(OceanBaseIn[idx]) || IsBorderCell(x, y, Uniforms.Width, Uniforms.Height))
    {
        BedrockDstRW[idx] = bed;
        SedimentDstRW[idx] = sed;
        WearHRW[idx] = wear;
        TotalHRW[idx] = bed + sed + ice;
        return;
    }

    const float hSelf = bed + sed;
    const float4 propsSelf = RockPropsIn[idx];
    float bedOut = 0.0;
    float sedOut = 0.0;
    float sedIn = 0.0;

    [unroll]
    for (int k = 0; k < 8; ++k)
    {
        const int nx = int(x) + k_D8Offset[k].x;
        const int ny = int(y) + k_D8Offset[k].y;

        if (nx < 0 || ny < 0 || nx >= int(Uniforms.Width) || ny >= int(Uniforms.Height))
        {
            continue;
        }

        const uint nIdx = CellIndex(uint(nx), uint(ny), Uniforms.Width);
        const float hNbr = SourceGroundH(nIdx);
        const float distM = Uniforms.DxM * k_D8DistScale[k];

        if (hSelf > hNbr)
        {
            const float2 flowOut = ComputeTalusTransfer(
                hSelf, hNbr, sed, propsSelf.z, propsSelf.w, distM, Uniforms.TalusRelax);
            bedOut += flowOut.x;
            sedOut += flowOut.y;
        }
        else if (hNbr > hSelf && !IsOceanCell(OceanBaseIn[nIdx]) && !IsBorderCell(uint(nx), uint(ny), Uniforms.Width, Uniforms.Height))
        {
            const float4 propsNbr = RockPropsIn[nIdx];
            const float2 flowIn = ComputeTalusTransfer(
                hNbr, hSelf, SedimentSrcIn[nIdx], propsNbr.z, propsNbr.w, distM, Uniforms.TalusRelax);
            // Both detached bedrock and loose scree from the higher neighbor arrive as sediment here.
            sedIn += flowIn.x + flowIn.y;
        }
    }

    bed -= bedOut;
    wear += bedOut;
    sed = max(0.0, sed - sedOut + sedIn);

    BedrockDstRW[idx] = bed;
    SedimentDstRW[idx] = sed;
    WearHRW[idx] = wear;
    TotalHRW[idx] = bed + sed + ice;
}
