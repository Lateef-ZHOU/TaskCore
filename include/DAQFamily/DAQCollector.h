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

// 一次采集请求的按值参数：累积时间与消费上下文（世界朝向、落盘根、会话目录、同步位）。
// 只能由官邸 paramsFor 校验后构造，存在即有效；字段只读。协程按卡保存它并交族口 begin，
// 模板层据此直接构造本次 Collector；重试照抄，完成帧自带处理与保存所需信息。
struct DAQParameters
{
    DAQParameters(const DAQParamsKey &, const int accumSec, std::optional<WorldModel> pose, std::optional<std::filesystem::path> saveRoot,
                  std::string sessionDir, const bool sync)
        : accumSec(accumSec), pose(std::move(pose)), saveRoot(std::move(saveRoot)), sessionDir(std::move(sessionDir)),
          sync(sync) {}

    const int accumSec;
    const std::optional<WorldModel> pose;
    const std::optional<std::filesystem::path> saveRoot; // nullopt = 不落盘
    const std::string sessionDir; // UTF-8
    const bool sync;
};

// 族基：等待器、任务与完成回调只认它（参数、帧时刻、是否判齐），不读通道；交付后只读。
class DAQCollector : public Collector<std::span<const unsigned char>, DAQParameters>
{
public:
    // 当前帧的到料时刻由型号按协议确定；完成后供落盘文件名和风廓线时间轴使用。
    [[nodiscard]] RxTime frameTime() const noexcept { return frameTime_; }

protected:
    // 派生构造必须显式交入请求参数；参数已由官邸 paramsFor 校验。
    explicit DAQCollector(DAQParameters parameters) : Collector(std::move(parameters)) {}
    // 非虚 + protected：与 Collector / GMBCollector 同判例——销毁恒经控制块记下的具体删除器，
    // 从不经本类指针 delete；protected 顺带把裸删门封死。
    ~DAQCollector() = default;

    // 仅型号 assemble 写：未完成时可随协议换帧更新，完成后公共 feed 不再改写。
    // 看门狗重试以同一参数另造新斗，帧时刻从初始值重来，不继承旧尝试的观测。
    RxTime frameTime_{};
};

// 具体类型须属于本族、沿用 feed；公开构造函数按已校验的请求参数造出完整、可写的自身（首次启动与看门狗重试共用）。
template <typename C>
concept DAQCollectorLike = std::derived_from<C, DAQCollector> && CollectorLike<C>
    && std::constructible_from<C, const DAQParameters &>
    && requires(const C c) { { c.channels() } -> std::same_as<const typename C::Frame &>; };
