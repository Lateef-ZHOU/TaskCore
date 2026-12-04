#pragma once
#include <chrono>
#include <cmath>
#include <concepts>
#include <cstddef>
#include <memory>
#include <numbers>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "GaussianFit.h"
#include "Matrix.h"
#include "Array1D.h"
#include "DataArrays.h"
#include "DAQFamily/PowerSpectrum.h"
#include "GMBFamily/GimbalModel.h"

// DAQ 反演、绘图和保存共用同一风廓线帧，距离映射在编译期确定。
template<MappingLike Range>
using WindProfileFrame = TimedArray1D<Range>;

// ============================================================
// RadialWindCalculation — 功率谱 → 逐距离点的径向风速 + CNR
//
// 一帧谱是距离点数 × 频点数的行主序矩阵，每一行是该距离点的一条频谱。
// 拟合峰位 x0 是频点坐标；风速由谱类型携带的「下标 → 风速」映射给出（均匀或非均匀皆可），
// 族基不持有波长、零风速参考等型号标定知识；分数下标在相邻两点间线性插值。
// 信号功率 = sqrt(2π)·|A·w|；噪声 = |d|·频点数；CNR = 10·log10(signal/noise)。
//
// 功率谱、径向风和 CNR 全程保留轴规格；Qt 登记由具体型号边界负责。
// ============================================================
namespace RadialWindCalculation
{

// 两个独立量纲的静态产物；只读份额保留原通道的距离轴。
template<class Range>
struct Result
{
    std::shared_ptr<const Array1D<Range>> ws;
    std::shared_ptr<const Array1D<Range>> cnr;
};

template<MappingLike Range, MappingLike Frequency, MappingLike Wind, class RowFit>
    requires requires(const RowFit &fit, std::size_t row) {
        { fit(row) } -> std::same_as<GaussianParams>;
    }
[[nodiscard]] Result<Range> Calc(const RowFit &fit)
{
    if constexpr (Frequency::count < 2) return {};
    auto ws = std::make_shared<Array1D<Range>>();
    auto cnr = std::make_shared<Array1D<Range>>();
    static constexpr Wind windAxis{};
    constexpr int rowCount = static_cast<int>(Range::count);
#pragma omp parallel for
    for (int row = 0; row < rowCount; ++row)
    {
        const GaussianParams p = fit(static_cast<std::size_t>(row));
        const double signal = std::sqrt(2.0 * std::numbers::pi) * std::abs(p.A * p.w);
        const double noise = std::abs(p.d) * static_cast<double>(Frequency::count);
        (*ws)[row] = windAxis.interpolate(p.x0);
        (*cnr)[row] = noise > 1e-30 ? 10.0 * std::log10(signal / noise) : 0.0;
    }
    return {std::move(ws), std::move(cnr)};
}

template<MappingLike Range, MappingLike Frequency, MappingLike Wind>
[[nodiscard]] Result<Range> Calc(const PowerSpectrum<Range, Frequency, Wind> &spectrum)
{
    return Calc<Range, Frequency, Wind>([&spectrum](std::size_t row) {
        const std::span<const double, Frequency::count> observed{spectrum.row(row)};
        return GaussFit<Frequency::count>(observed).params;
    });
}
} // namespace RadialWindCalculation

// ============================================================
// WindProfile — 多波束径向风反演风廓线
//
// 一轮 ≥4 个不同方位的波束（各自世界系方位角/高度角 + 一列径向风速），最小二乘解出
// 固定时间与平均高度角后，直接在最终帧中计算各高度门的 ENU 向量 (u,v,w)。
//
// Input 按值持有朝向及径向风的只读共享份额；Calc 借用调用方已准备的波束列表，不另存历史。
// ============================================================
namespace WindProfile
{
    // 当前业务采用四束：Calc 的接收下限、DAQ 最近完成帧历史容量和四轴计划束数须一致。
    // 这是业务约束，不是解出三个风分量的数学最小束数；改变扫描束数还须同步修改计划页面与编排。
    inline constexpr int kBeams = 4;

    template<MappingLike Range>
    struct Input
    {
        /// 该波束的**世界朝向**（只读方位与高度；翻滚与光束无关）。**空 = 朝向未知**。
        /// **参考系由类型钉住**：只收 `WorldModel`，由编排层经云台族口 `worldOf` 换好再交——
        /// 收一袋裸数的话，喂进来的若是云台角，基座一歪就指错且不响。
        std::optional<WorldModel> dir;
        std::shared_ptr<const Array1D<Range>> ws; ///< 逐点径向风速；距离轴由类型确定
    };

    // 反演直接生成带到料时刻的只读整帧；层数组属于该帧，失败返回空份额。
    template<MappingLike Range>
    [[nodiscard]] std::shared_ptr<const WindProfileFrame<Range>> Calc(std::span<const Input<Range>> beams,
        std::chrono::system_clock::time_point at)
    {
        const int N = static_cast<int>(beams.size());
        if (N < kBeams) return {};
        for (const auto &b : beams)
            if (!b.dir || !b.ws) return {}; // 任一束朝向未知（无云台 / 到位斗上还没有实测位形）→ 整组不反演

        constexpr double DEG_TO_RAD = std::numbers::pi / 180.0;

        // 设计矩阵每行 = 波束世界指向的单位矢量（ENU 球面→笛卡尔，方位/高度，本就是风反演的内核）。
        std::vector<double> A(N * 3);
        for (int i = 0; i < N; ++i)
        {
            const double h = beams[i].dir->azimuth() * DEG_TO_RAD;
            const double v = beams[i].dir->elevation() * DEG_TO_RAD;
            const double cv = std::cos(v);
            A[i * 3 + 0] = std::sin(h) * cv;
            A[i * 3 + 1] = std::cos(h) * cv;
            A[i * 3 + 2] = std::sin(v);
        }

        LinAlg::Matrix<3, 3> AtA;
        for (int i = 0; i < N; ++i)
        {
            const double x = A[i * 3], y = A[i * 3 + 1], z = A[i * 3 + 2];
            AtA = AtA + LinAlg::Matrix<3, 3>{x * x, x * y, x * z,
                                            y * x, y * y, y * z,
                                            z * x, z * y, z * z};
        }

        const auto AtA_inv = LinAlg::SquareMatrix<3>{AtA}.inverse();
        if (!AtA_inv) return {}; // 伪逆 (AᵀA)⁻¹ 奇异 → 几何退化

        std::vector<double> Pinv(3 * N, 0.0);
        for (int r = 0; r < 3; ++r)
            for (int i = 0; i < N; ++i)
            {
                double val = 0.0;
                for (int c = 0; c < 3; ++c)
                    val += (*AtA_inv)(r, c) * A[i * 3 + c];
                Pinv[r * N + i] = val;
            }

        // 同一距离轴在类型上保证各束的层数和距离网格一致。
        constexpr int nGates = static_cast<int>(Range::count);

        // 高度 = 斜距 × **sin**(高度角)。高度角自水平面起、抬头为正（WorldModel 的 el），
        // 与上面设计矩阵的竖直分量 sin(v) 是同一个口径。
        // ⚠ 别写成 cos：高度 = 斜距 × cos 是**天顶角**口径的式子，而喂进来的是高度角。写反了不会
        // 报错——60° 高度角下算出的高度只有正确值的 58%（cos60° / sin60°），还随风廓线一起落盘；
        // 只有 45° 时两者碰巧相等。
        double meanEl = 0.0;
        for (int i = 0; i < N; ++i) meanEl += beams[i].dir->elevation() * DEG_TO_RAD;
        meanEl /= N;
        const double sinEl = std::sin(meanEl);
        if (!(sinEl > 0.0)) return {};
        auto result = std::make_shared<WindProfileFrame<Range>>(at, sinEl);
        const double *pinvU = Pinv.data() + 0 * N;
        const double *pinvV = Pinv.data() + 1 * N;
        const double *pinvW = Pinv.data() + 2 * N;

#pragma omp parallel for
        for (int k = 0; k < nGates; ++k)
        {
            double uk = 0.0, vk = 0.0, wk = 0.0;
            bool valid = true;
            for (int i = 0; i < N; ++i)
            {
                const double vr = (*beams[i].ws)[k]; // const 元素直读
                if (!std::isfinite(vr)) { valid = false; break; }
                uk += pinvU[i] * vr;
                vk += pinvV[i] * vr;
                wk += pinvW[i] * vr;
            }
            (*result)[k] = valid ? std::optional<LinAlg::ColumnVector<3>>(std::in_place, uk, vk, wk) : std::nullopt;
        }
        return result; // 转交 const 份额，不搬运数组。
    }
} // namespace WindProfile
