#pragma once
#include <cmath>

namespace karaoke {
inline bool validSample(float x) noexcept { return std::isfinite(x) && std::abs(x)<=8.f; }
inline float safeSample(float x) noexcept { return validSample(x) ? x : 0.f; }
}
