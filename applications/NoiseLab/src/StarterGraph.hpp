#pragma once
#ifndef DIAMOND_DOGS_NOISE_LAB_STARTER_GRAPH_HPP
#define DIAMOND_DOGS_NOISE_LAB_STARTER_GRAPH_HPP

namespace graphdoc
{
    class GraphDocument;
}

namespace noise_lab
{

/** Adds a small terrain to an empty document, as one undo step: ridges where a slow noise is high, plains elsewhere. */
void AddStarterGraph(graphdoc::GraphDocument& document);

}

#endif // !DIAMOND_DOGS_NOISE_LAB_STARTER_GRAPH_HPP
