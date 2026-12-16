#pragma once
#include <array>
#include <chrono>
#include <cstddef>
#include <optional>
#include <span>

#include "AxisMapping.h"
#include "Matrix.h"
#include "ObjectPolicy.h"

// A DAQ wind profile: one optional ENU vector per fixed range bin, with
// measurement time and the per-frame scale that converts slant range to height.
template<MappingLike Range>
class WindProfileFrame final
    : public std::array<std::optional<LinAlg::ColumnVector<3>>, Range::count>,
      public std::chrono::system_clock::time_point
{
    using Winds = std::array<std::optional<LinAlg::ColumnVector<3>>, Range::count>;
public:
    using AxisType = Range;
    using TimePoint = std::chrono::system_clock::time_point;
    const double scale;

    constexpr WindProfileFrame(TimePoint time, double scaleValue) noexcept
        : Winds{}, TimePoint(time), scale(scaleValue) {}
    DISABLE_COPY_MOVE(WindProfileFrame)

    [[nodiscard]] double position(const std::size_t index) const noexcept { return axis.at(index) * scale; }
    [[nodiscard]] double start() const noexcept { return axis.at(0) * scale; }
    [[nodiscard]] double step() const noexcept requires LinearMappingLike<Range> { return Range::step * scale; }

    [[nodiscard]] std::span<const std::optional<LinAlg::ColumnVector<3>>, Range::count> values() const & noexcept
    { return static_cast<const Winds &>(*this); }
    auto values() const && = delete;

    static constexpr Range axis{};
};
