#include "RecipeHold.hpp"
#include "ContentTypes.hpp"
#include "RecipeTable.hpp"
#include <span>
#include <utility>

namespace cc
{
    RecipeHold::RecipeHold(RecipeTable& table, std::span<const RecipeId> recipes)
        : table{ &table }, recipes(recipes.begin(), recipes.end())
    {
        for (const RecipeId recipe : recipes)
        {
            table.hold(recipe);
        }
    }

    RecipeHold::~RecipeHold()
    {
        release();
    }

    RecipeHold::RecipeHold(const RecipeHold& other) : table{ other.table }, recipes{ other.recipes }
    {
        for (const RecipeId recipe : recipes)
        {
            table->hold(recipe);
        }
    }

    RecipeHold& RecipeHold::operator=(const RecipeHold& other)
    {
        RecipeHold copy{ other };
        std::swap(table, copy.table);
        std::swap(recipes, copy.recipes);

        return *this;
    }

    RecipeHold::RecipeHold(RecipeHold&& other) noexcept
        : table{ std::exchange(other.table, nullptr) }, recipes{ std::exchange(other.recipes, {}) }
    {
    }

    RecipeHold& RecipeHold::operator=(RecipeHold&& other) noexcept
    {
        if (this != &other)
        {
            release();
            table = std::exchange(other.table, nullptr);
            recipes = std::exchange(other.recipes, {});
        }

        return *this;
    }

    void RecipeHold::release() noexcept
    {
        for (const RecipeId recipe : recipes)
        {
            table->release(recipe);
        }

        recipes.clear();
    }
}
