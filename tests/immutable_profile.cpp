#include "DAQFamily/DAQFrames.h"
#include <array>
#include <concepts>
#include <type_traits>
#include <utility>

using ImmutableRange = LinearMapping<30.0, 15.0, 3>;
using ImmutableFrequency = LinearMapping<79.0, 1.0, 2>;
using ImmutableSpectrum = PowerSpectrum<ImmutableRange, ImmutableFrequency, ImmutableFrequency>;
using Frame = WindProfileFrame<ImmutableRange>;
static_assert(std::is_nothrow_constructible_v<Frame, std::chrono::system_clock::time_point, double>);
using Time = std::chrono::system_clock::time_point;
using Wind = std::optional<LinAlg::ColumnVector<3>>;
static_assert(std::derived_from<Frame, std::array<Wind, ImmutableRange::count>>);
static_assert(std::derived_from<Frame, Time>);
static_assert(std::same_as<decltype(std::declval<Frame &>().at(0)), Wind &>);
static_assert(std::same_as<decltype(std::declval<const Frame &>().at(0)), const Wind &>);
static_assert(!std::is_convertible_v<const Frame &, Time &>);
static_assert(std::same_as<decltype(WindProfile::Calc<ImmutableRange>({}, Time{})), std::shared_ptr<const Frame>>);
static_assert(!std::is_copy_constructible_v<ImmutableSpectrum> && !std::is_move_constructible_v<ImmutableSpectrum>);
static_assert(!std::is_copy_assignable_v<ImmutableSpectrum>);
static_assert(!std::is_copy_constructible_v<Array1D<ImmutableRange>> && !std::is_move_constructible_v<Array1D<ImmutableRange>>);
static_assert(!std::is_copy_assignable_v<Array1D<ImmutableRange>>);
static_assert(!std::is_copy_constructible_v<Frame> && !std::is_move_constructible_v<Frame>);
static_assert(!std::is_copy_assignable_v<Frame> && !std::is_move_assignable_v<Frame>);
int main() { return 0; }
