//
// Created by Saadat Baig, 09.12.2026
//
#pragma once


namespace CAAS
{
#ifdef __APPLE__
    inline constexpr auto moduleExtension = ".dylib";
#elif defined(__linux__)
    inline constexpr auto moduleExtension = ".so";
#else
#error Unsupported CAAS platform
#endif

}
