#pragma once
#ifndef DIAMOND_DOGS_PLATFORM_SYSTEM_HDR_SUPPORT_HPP
#define DIAMOND_DOGS_PLATFORM_SYSTEM_HDR_SUPPORT_HPP
#include "PlatformTypes.hpp"

/**
 * @file PlatformDisplayInfo.hpp
 * @brief Platform-specific display information stub for Linux.
 */

/** @brief Queries platform API, discovering if HDR is both supported and currently enabled. */
bool IsHDRSupportedAndEnabled();

/** @brief Retrieves information about the primary display by querying platform API. */
DisplayInfo RetrievePlatformPrimaryDisplayInfo() noexcept;

#endif // !DIAMOND_DOGS_PLATFORM_SYSTEM_HDR_SUPPORT_HPP