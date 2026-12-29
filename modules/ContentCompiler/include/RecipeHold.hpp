#pragma once
#ifndef DIAMOND_DOGS_CC_RECIPE_HOLD_HPP
#define DIAMOND_DOGS_CC_RECIPE_HOLD_HPP
#include "ContentTypes.hpp"
#include <span>
#include <vector>

namespace cc
{
    class RecipeTable;

    // Pins a set of recipes and their transitive inputs in RecipeTable while an authored graph remains open.
    class RecipeHold
    {
    public:
        RecipeHold() = default;
        // table must outlive the hold and every copy of it.
        RecipeHold(RecipeTable& table, std::span<const RecipeId> recipes);
        ~RecipeHold();
        RecipeHold(const RecipeHold& other);
        RecipeHold& operator=(const RecipeHold& other);
        RecipeHold(RecipeHold&& other) noexcept;
        RecipeHold& operator=(RecipeHold&& other) noexcept;

    private:
        void release() noexcept;

        RecipeTable* table{ nullptr };
        std::vector<RecipeId> recipes;
    };
}

#endif // !DIAMOND_DOGS_CC_RECIPE_HOLD_HPP
