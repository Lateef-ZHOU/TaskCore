#include "DAQFamily/DAQFrames.h"
#include "GridSmoothing.h"
#include "ObjectPolicy.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <numbers>
#include <span>

using TestRange = LinearMapping<30.0, 15.0, 2>;
using TestFrequency = LinearMapping<10.0, 2.0, 17>;
using TestWind = LinearMapping<0.0, 1.0, 17>;
using TestSpectrum = PowerSpectrum<TestRange, TestFrequency, TestWind>;

// 帧类型的基本布局和行为。
static_assert(sizeof(TestSpectrum) == sizeof(std::array<double, 34>));
static_assert(sizeof(Array1D<TestRange>) == sizeof(std::array<double, 2>));
static_assert(sizeof(Array1D<TestRange>) == sizeof(std::array<double, 2>));
static_assert(TestSpectrum{}[33] == 0);

template<class T> concept CanBorrowRow = requires(T &&s) {
    { std::forward<T>(s).row(0) } -> std::same_as<std::span<const double>>;
};
static_assert(CanBorrowRow<TestSpectrum&> && CanBorrowRow<const TestSpectrum&>);
static_assert(!CanBorrowRow<TestSpectrum> && !CanBorrowRow<const TestSpectrum>);
static_assert(noexcept(std::declval<const TestSpectrum&>().row(0)));

static_assert([] {
    TestSpectrum spectrum;
    const auto lastRowOffset = spectrum.size() - TestFrequency::count;
    spectrum[lastRowOffset] = 7.0;
    spectrum[spectrum.size() - 1] = 11.0;
    const auto lastRow = spectrum.row(1);
    return spectrum.row(0).size() == TestFrequency::count
        && lastRow.size() == TestFrequency::count
        && lastRow.data() == &spectrum[lastRowOffset]
        && lastRow.front() == 7.0 && lastRow.back() == 11.0
        && spectrum.row(2).empty()
        && spectrum.row(std::numeric_limits<std::size_t>::max()).empty();
}());

// 径向风帧。
static_assert(std::same_as<decltype(std::declval<Array1D<TestRange>&>()[0]), double&>);
static_assert(!std::is_convertible_v<Array1D<TestRange>*, std::array<double, 2>*>);
static_assert(StationaryObject<TestSpectrum> && StationaryObject<Array1D<TestRange>>
    && StationaryObject<Array1D<TestRange>>);
// 径向风与 CNR 合并为同一容器，不再靠类型区分。

// 映射的静态成员。
static_assert(TestFrequency::count == 17);
static_assert(TestWind::count == TestFrequency::count);
static_assert(TestWind{}.interpolate(0.5) == 0.5);
static_assert(TestWind{}.interpolate(-1.0) == 0.0 && TestWind{}.interpolate(99.0) == 16.0);
static_assert(TestRange::count == 2);

// 非均匀单调轴允许递减。
struct DescendingEdges final
{
    static constexpr std::size_t size = 3;
    [[nodiscard]] static consteval std::array<double, size> makeCoordinates() noexcept { return {75.0, 15.0, 0.0}; }
};
using DescendingRange = MonotonicTableMapping<DescendingEdges>;
static_assert(DescendingRange::count == 3 && DescendingRange{}.at(DescendingRange::count - 1) == 0.0
    && sizeof(Grid2D<DescendingRange, TestFrequency>) == sizeof(std::array<double, 51>));
static_assert(TestRange{}.at(TestRange::count - 1) == 45.0
    && TestRange{}.indexAt(37.5) == 0.5 && TestRange{}.indexAt(-100.0) == 0.0
    && TestRange{}.indexAt(1000.0) == 1.0);
static_assert(DescendingRange{}.indexAt(30.0) == 0.75);
static_assert(DescendingRange{}.indexAt(100.0) == 0.0 && DescendingRange{}.indexAt(-10.0) == 2.0);
using TinyStepRange = LinearMapping<10.0, 1e-20, 3>;
static_assert(TinyStepRange{}.indexAt(100.0) == 2.0);
using ZeroStepRange = LinearMapping<10.0, 0.0, 3>;
static_assert(ZeroStepRange{}.indexAt(100.0) == 0.0);

// 非单调表映射（风速等值映射）：不做单调校验，逐点取值。
struct WindTableGenerator final
{
    static constexpr std::size_t size = 3;
    [[nodiscard]] static consteval std::array<double, size> makeCoordinates() noexcept { return {5.0, 1.0, 3.0}; }
};
using WindTable = TableMapping<WindTableGenerator>;
static_assert(ValueObject<DescendingEdges> && ValueObject<WindTableGenerator>);
static_assert(MonotonicMappingLike<TestRange> && MonotonicMappingLike<DescendingRange>);
static_assert(!MonotonicMappingLike<WindTable>);
static_assert(WindTable::count == 3 && WindTable{}.at(0) == 5.0 && WindTable{}.at(2) == 3.0);
static_assert(WindTable{}.interpolate(0.5) == 3.0);

// 不同的标定即不同类型。
using ShiftedFrequency = LinearMapping<10.0, 1.0, 17>;
static_assert(!std::same_as<TestSpectrum, PowerSpectrum<TestRange, ShiftedFrequency, TestWind>>);

// 径向风计算入口。
template<class T>
concept CanCalculate = requires(const T &value) { RadialWindCalculation::Calc(value); };
static_assert(CanCalculate<TestSpectrum>);
static_assert(std::derived_from<TestSpectrum, Grid2D<TestRange, TestFrequency>>);
template<class Wind>
concept CanBindWind = requires { typename PowerSpectrum<TestRange, TestFrequency, Wind>; };
static_assert(CanBindWind<TestWind>);
static_assert(!CanBindWind<void> && !CanBindWind<WindTable>);
static_assert(!CanCalculate<Grid2D<TestRange, TestFrequency>>);

// 径向风帧的基本读写。
int main()
{
    Array1D<TestRange> wind;
    if (wind[0] != 0 || wind[1] != 0) return 1;
    wind[0] = -3.5; wind[1] = 8.0;
    if (wind[0] != -3.5 || wind[1] != 8.0) return 2;
    if (!std::isnan(TestWind{}.interpolate(std::numeric_limits<double>::quiet_NaN()))) return 3;
    auto values = std::make_shared<TestSpectrum>();
    (*values)[0] = 12.0;
    const std::shared_ptr<const TestSpectrum> source = values;
    const auto smoothed = smoothAlong<GridAxis::Column>(source, LinAlg::RowVector<3>{0.0, 1.0, 0.0});
    static_assert(std::same_as<decltype(smoothed), const std::shared_ptr<const TestSpectrum>>);
    if (!smoothed || (*smoothed)[0] != 12.0) return 4;
    return 0;
}
