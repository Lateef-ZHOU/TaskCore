#pragma once
#include <concepts>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>

#include "GMBFamily/GimbalModel.h"
#include "RunBase.h" // Collector 契约基类

// 采集参数的通行证：构造与析构受保护，族外造不出来。DAQFamily 以 protected 方式继承它，
// 官邸 paramsFor 以 *this 出示；参数构造必须交入通行证，于是只有型号校验过的参数才存在。
class DAQParamsKey
{
protected:
    DAQParamsKey() = default;
    ~DAQParamsKey() = default;
};

// 预参由官邸校验后签发；协程逐次填写实参。Collector 按 const 值保存下单时的快照。
struct DAQParameters
{
    struct Runtime
    {
        std::optional<WorldModel> pose;
        std::optional<std::filesystem::path> saveRoot; // nullopt 表示不落盘
        std::string sessionDir; // UTF-8
        bool sync = false;
    };

    Runtime runtime{};
    virtual ~DAQParameters() = 0;
};

inline DAQParameters::~DAQParameters() = default;

// 运行槽、重试和保存持有下单时的值；协程随后可以填写下一束实参。
struct DAQSnapshot
{
    int accumSec;
    DAQParameters::Runtime runtime;
};

template<class Model>
struct DAQModelParameters final : DAQParameters
{
    DAQModelParameters(const DAQParamsKey &, int seconds) : accumSec(seconds) {}
    const int accumSec;
    [[nodiscard]] DAQSnapshot snapshot() const { return {accumSec, runtime}; }
};

// 族基：等待器、任务与完成回调只认它（参数、帧时刻、是否判齐），不读通道；交付后只读。
class DAQCollector : public Collector<std::span<const unsigned char>, DAQSnapshot>
{
public:
    // 当前帧的到料时刻由型号按协议确定；完成后供落盘文件名和风廓线时间轴使用。
    [[nodiscard]] RxTime frameTime() const noexcept { return frameTime_; }

protected:
    // 派生构造必须显式交入请求参数；参数已由官邸 paramsFor 校验。
    explicit DAQCollector(DAQSnapshot parameters) : Collector(std::move(parameters)) {}
    // 非虚 + protected：与 Collector / GMBCollector 同判例——销毁恒经控制块记下的具体删除器，
    // 从不经本类指针 delete；protected 顺带把裸删门封死。
    ~DAQCollector() = default;

    // 仅型号收集器写：未完成时可随协议换帧更新，完成后公共 feed 不再改写。
    // 看门狗重试以同一参数另造新斗，帧时刻从初始值重来，不继承旧尝试的观测。
    RxTime frameTime_{};
};

// 具体类型须属于本族、沿用 feed；公开构造函数按已校验的请求参数造出完整、可写的自身（首次启动与看门狗重试共用）。
template <typename C>
concept DAQCollectorLike = std::derived_from<C, DAQCollector> && CollectorLike<C>
    && std::constructible_from<C, const DAQSnapshot &>;
