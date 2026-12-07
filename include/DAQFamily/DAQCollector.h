#pragma once
#include <array>
#include <concepts>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "DAQFamily/PowerSpectrum.h"
#include "GaussianFit.h"
#include "GMBFamily/GimbalModel.h"
#include "GridSmoothing.h"
#include "ObjectPolicy.h"
#include "RunBase.h" // Collector 契约基类

// 采集参数的通行证：构造与析构受保护，族外造不出来。DAQFamily 以 protected 方式继承它，
// 官邸 paramsFor 以 *this 出示；参数构造必须交入通行证，于是只有型号校验过的参数才存在。
class DAQParamsKey
{
protected:
    DAQParamsKey() = default;
    ~DAQParamsKey() = default;
};

// 官邸持有型号预参。协程可在原型上逐束填写实参，Device 只向外发布 const 完成帧。
class DAQCollector : public Collector<std::span<const unsigned char>>, protected DAQParamsKey
{
public:
    struct Runtime
    {
        std::optional<WorldModel> pose;
        std::optional<std::filesystem::path> saveRoot;
        std::string sessionDir;
        bool sync = false;
    };
    Runtime runtime;

    // DAQ 停止可以携带当前尝试的请求号；经族基份额调用时仍使用该实例的命令。
    [[nodiscard]] virtual std::vector<std::vector<unsigned char>> buildStop() const { return Collector::buildStop(); }

    // 当前帧的到料时刻由型号按协议确定；完成后供落盘文件名和风廓线时间轴使用。
    [[nodiscard]] RxTime frameTime() const noexcept { return frameTime_; }

protected:
    // 型号在 makeSelf 中复制本次时参，收集区由新尝试独立持有。
    explicit DAQCollector(Runtime timing) : runtime(std::move(timing)) {}
    // 非虚 + protected：与 Collector / GMBCollector 同判例——销毁恒经控制块记下的具体删除器，
    // 从不经本类指针 delete；protected 顺带把裸删门封死。
    ~DAQCollector() = default;

    // 两段拟合和显示共用这三份平滑谱。
    template<MappingLike Range, MappingLike Frequency, MappingLike Wind>
    [[nodiscard]] static auto makeSmoothedRowFit(
        const std::shared_ptr<const PowerSpectrum<Range, Frequency, Wind>> &spectrum, int coarseMaxIter)
    {
        struct SmoothedRowFit final
        {
            std::array<std::shared_ptr<const PowerSpectrum<Range, Frequency, Wind>>, 3> spectra;
            int coarseMaxIter;

            [[nodiscard]] GaussianParams operator()(std::size_t row) const
            {
                const std::span<const double, Frequency::count> coarse{spectra[1]->row(row)};
                const std::span<const double, Frequency::count> observed{spectra[2]->row(row)};
                const GaussianParams initial = GaussFit<Frequency::count>(coarse, coarseMaxIter).params;
                return GaussFit<Frequency::count>(observed, initial).params;
            }
        };
        static_assert(ValueObject<SmoothedRowFit>);
        const auto averaged = smoothAverage<GridAxis::Row, 3>(spectrum);
        return SmoothedRowFit{{averaged, smoothHann<GridAxis::Column, 7>(averaged),
            smoothGaussian<GridAxis::Column, 3>(averaged)}, coarseMaxIter};
    }

    // 仅型号收集器写：未完成时可随协议换帧更新，完成后公共 feed 不再改写。
    // 看门狗重试以同一参数另造新斗，帧时刻从初始值重来，不继承旧尝试的观测。
    RxTime frameTime_{};
};

// 具体类型须属于本族、沿用 feed；makeSelf 从该型号的配置创建空收集区。
template <typename C>
concept DAQCollectorLike = std::derived_from<C, DAQCollector> && CollectorLike<C>;
