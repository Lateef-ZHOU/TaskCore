#pragma once
#include "Grid2D.h"

// 同一频点下标同时索引频率轴和风速映射。
template<MappingLike Range, MappingLike Frequency, MappingLike Wind>
    requires (Frequency::count == Wind::count)
class PowerSpectrum final : public Grid2D<Range, Frequency>
{
public:
    using WindType = Wind;
    constexpr PowerSpectrum() noexcept = default;
};

static_assert(StationaryObject<PowerSpectrum<LinearMapping<0.0, 1.0, 1>,
    LinearMapping<0.0, 1.0, 1>, LinearMapping<0.0, 1.0, 1>>>);
