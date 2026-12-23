#pragma once
#ifndef DIAMOND_DOGS_DESTROY_AND_WAIT_TEST_FIXTURE_HPP
#define DIAMOND_DOGS_DESTROY_AND_WAIT_TEST_FIXTURE_HPP
#include <cstdint>

struct GraphicsResource;
class ResourceContext;

/** @brief Destroys `resource` and waits until its objects are freed. A destroy waits for every registered consumer
 *  timeline (a live graph has one), and the context reads those timelines only in Tick, so this calls Tick while it
 *  waits. Prints to stderr and returns false when the destroy fails or `timeout_ns` passes. */
[[nodiscard]] bool DestroyAndWait(ResourceContext& resources, const GraphicsResource& resource, uint64_t timeout_ns);

#endif // !DIAMOND_DOGS_DESTROY_AND_WAIT_TEST_FIXTURE_HPP
