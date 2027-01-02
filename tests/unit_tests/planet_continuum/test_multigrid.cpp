#include <gtest/gtest.h>

#include "SphereMesh.hpp"
#include "SphereTypes.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace
{
    using continuum::sphere::MultigridData;

    constexpr double k_RadiusKm = 6371.0;
    constexpr uint32_t k_Order = 4u;

    // The terms of each A P block, as GalApCS reads them, against the definition of the product
    TEST(MultigridTests, ProductTermsAreTheBlocksAndSlotsThatNameTheColumn)
    {
        const MultigridData mg = continuum::sphere::BuildMultigridData(continuum::sphere::BuildSphereMesh(k_Order, k_RadiusKm));

        for (size_t level = 0; level + 1u < mg.GalCols.size(); ++level)
        {
            const std::vector<uint32_t>& rowStart = mg.GalRowStart[level];
            const std::vector<uint32_t>& entries = mg.ApEntry[level];
            ASSERT_EQ(entries.size(), mg.ApCols[level].size() + 1u);

            for (size_t block = 0; block + 1u < entries.size(); ++block)
            {
                const uint32_t row = entries[block] >> 8u;
                const uint32_t next = entries[block + 1u];
                const uint32_t rowTerms = 4u * (rowStart[row + 1u] - rowStart[row]);
                const uint32_t end = ((next >> 8u) == row) ? (next & 255u) : rowTerms;
                std::vector<uint32_t> wanted;
                std::vector<uint32_t> found;

                for (uint32_t term = 0; term < rowTerms; ++term)
                {
                    const uint32_t cell = mg.GalCols[level][rowStart[row] + (term / 4u)];

                    if (mg.ProlongIdx[level][(size_t{ cell } * 4u) + (term % 4u)] == mg.ApCols[level][block])
                    {
                        wanted.push_back(term);
                    }
                }

                for (uint32_t at = entries[block] & 255u; at < end; ++at)
                {
                    found.push_back(mg.ApTerms[level][(size_t{ rowStart[row] } * 4u) + at]);
                }

                ASSERT_EQ(found, wanted) << "level " << level << ", block " << block;
            }
        }
    }

    // The terms of each coarse block, as GalRapCS reads them, against a search of each gathered row of A P
    TEST(MultigridTests, CoarseTermsAreTheGatheredRowsThatHaveTheColumn)
    {
        const MultigridData mg = continuum::sphere::BuildMultigridData(continuum::sphere::BuildSphereMesh(k_Order, k_RadiusKm));

        for (size_t level = 1u; level < mg.GalCols.size(); ++level)
        {
            const std::vector<uint32_t>& rowStart = mg.GalRowStart[level];
            const std::vector<uint32_t>& gatherStart = mg.RestrictStart[level];
            const std::vector<uint32_t>& apStart = mg.ApRowStart[level - 1u];
            const std::vector<uint32_t>& apCols = mg.ApCols[level - 1u];

            for (size_t row = 0; row + 1u < rowStart.size(); ++row)
            {
                for (size_t block = rowStart[row]; block < rowStart[row + 1u]; ++block)
                {
                    std::vector<uint32_t> wanted;
                    std::vector<uint32_t> found;

                    for (uint32_t entry = gatherStart[row]; entry < gatherStart[row + 1u]; ++entry)
                    {
                        const uint32_t cell = mg.RestrictList[level][entry] / 4u;

                        for (uint32_t at = apStart[cell]; at < apStart[cell + 1u]; ++at)
                        {
                            if (apCols[at] == mg.GalCols[level][block])
                            {
                                wanted.push_back(((entry - gatherStart[row]) * 256u) + at - apStart[cell]);
                            }
                        }
                    }

                    for (size_t at = mg.RapTermStart[level][block]; at < mg.RapTermStart[level][block + 1u]; ++at)
                    {
                        found.push_back(mg.RapTerms[level][at]);
                    }

                    ASSERT_EQ(found, wanted) << "level " << level << ", block " << block;
                }
            }
        }
    }
}
