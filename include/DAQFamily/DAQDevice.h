#pragma once
#include <string>
#include <format>
#include <chrono>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <system_error>
#include <utility>
#include <QDir>
#include <QUrl>

#include "DAQFamily/DAQCollector.h"          // 通道元组与不可变请求参数
#include "DeviceCoro.h"           // DeviceCoro / LockRequest / HeldLock / RunAwaiter（测试采集协程）
#include "DeviceBase.h" // DeviceBase / Device<H,C>
#include "FamilyBase.h" // FamilyBase / FamilyDevice（族接口与共同实现）
#include "RunBase.h"    // DoneFn<C> / DeviceLock / CollectorLike

// 采集卡族定义标准能力；纯 C++ 旁支，不继承 QObject（唯一 QObject 来自末端继承的 Handle）。
// 模板层同时继承具体 Device 与本类；编排只持族引用，通过 device() 使用锁，不认识具体 Handle 或 Collector。
// Collector 在收包线程收齐末包时完成标准处理；主线程发显示信号、提交独立线程保存，并反演风廓线。
// 请求为采集参数（协程按卡保存），账本元素为 DAQCollector；begin / stop / device() 由 FamilyBase 声明。
class DAQFamily : public FamilyBase<DAQParameters, DAQCollector>, protected DAQParamsKey
{
public:

    // pcap 读取政策：批量收谱采用 100 ms 读取超时与 4 MB 内核缓冲，具体帧尺寸由型号定义。
    // 缓冲可容纳的帧数随型号变化，不保证固定帧数或不丢包。末包解析与拟合占住收包线程期间，
    // 新到报文仍需缓冲；正常等待链在完成后才发下一请求，但看门狗可能在处理期间重试。
    // 因此时限需要涵盖收包及处理耗时，大帧、多卡下的余量需实测。
    static constexpr std::chrono::milliseconds kPcapReadTimeout{100};
    static constexpr int kPcapKernelBufferBytes = 4 * 1024 * 1024;

    // 由原始量构造本型号的采集参数：累积时间超出本型号范围时返回空并记录原因；不造 Collector、不发令。
    // 这是造出 DAQParameters 的唯一入口：型号以 *this 出示通行证。任务与单卡测试在发令前调用，为空即拒绝启动。
    [[nodiscard]] virtual std::optional<DAQParameters> paramsFor(int accumSec, std::optional<WorldModel> pose,
        std::optional<std::filesystem::path> saveRoot, std::string sessionDir, bool sync) const = 0;
};

// 模板层继承具体 Device 与族基：Device 按参数造斗；本层提供单卡测试与通道通知。
// 风廓线历史、反演与 profilesReady 由具体官邸实现，族层不保存四束历史。
template <HandleLike HandleT, DAQCollectorLike CollectorT>
class DAQDevice : public FamilyDevice<HandleT, CollectorT, DAQFamily>
{
public:
    // 元组仅复制小型只读份额；不保活 Collector 的原始收包缓冲。Qt 边界传递此共享元组。
    using Channels = std::shared_ptr<const typename CollectorT::Frame>;
    virtual void channelsReady(const Channels &channels) = 0;
private:
    using DeviceT = Device<HandleT, CollectorT>;
protected:
    DAQDevice(const std::string &name, const std::string &subtitle, QObject *parent)
        : FamilyDevice<HandleT, CollectorT, DAQFamily>(name, subtitle, parent)
    {
        static_assert(DeviceLifecycleLayer<DAQDevice, decltype(&DAQDevice::PreDestruction)>);
    }

    // 本层的访问源是测试协程：它借用设备锁和等待器，先于 Device 层撤销。
    void PreDestruction() noexcept override
    {
        cancelTest();
        DeviceT::PreDestruction();
    }

public:
    ~DAQDevice() override = default;


    // ── 采集测试（设备页的两个按钮）：只占本卡的锁，循环采集直到停止 ─────────────────────
    // 没有云台：朝向传空、同步位恒假，触发不了风廓线反演。同一时刻只跑一个测试；与编排的互斥由设备锁
    // 天然保证，UI 不做门控。
    // 官邸交入设置与会话名快照；族层不决定文件命名格式。目录仅在启用保存时转换。
    void startTest(const int accumSec, const bool save, const QUrl &folder, std::string sessionDir)
    {
        if (testCoro_ && !testCoro_->done())
        {
            Q_EMIT this->logMessage("测试正在进行中");
            return;
        }
        std::optional<std::filesystem::path> saveRoot;
        if (save)
        {
            const auto localFolder = folder.toLocalFile();
            if (!folder.isLocalFile() || localFolder.isEmpty())
            {
                Q_EMIT this->logMessage("选中的不是本机目录，未启动采集");
                return;
            }
            saveRoot = QDir(localFolder).filesystemPath();
        }
        // 没有云台：朝向为空、同步位恒假；参数不合本型号即不起协程。
        auto parameters = this->paramsFor(accumSec, std::nullopt, std::move(saveRoot), std::move(sessionDir), false);
        if (!parameters)
            return;
        // 裸 new 刻意：make_unique 走转发必索 move（DeviceCoro 不可动），prvalue 直构保证省略。
        // 锁请求交给准备模块（promise 的构造函数）：本卡只占自己这一台。
        testCoro_.reset(new DeviceCoro(runTest(LockRequest{"设备控制", {*this}}, std::move(*parameters))));
    }
    // 预析构及停止按钮共用；取消时设备各层仍在，等待器可安全撤单。
    void cancelTest() noexcept { testCoro_.reset(); }

private:
    // 测试采集协程：取令牌 → 每轮交等待器一份采集参数，经 begin 启动；
    // 完成帧由设备自行消费；会话目录名取自启动时交入的参数，各轮共用。
    DeviceCoro runTest(LockRequest, const DAQParameters parameters)
    {
        // 试锁已由**准备模块**（promise 的构造函数）在本行之前做完；这里只取那枚令牌——begin 要出示它。
        const auto lock = co_await HeldLock{};
        if (!lock)
        {
            Q_EMIT this->logMessage("设备已被占用或未连接");
            co_return;
        }
        std::string destination = "，不落盘";
        if (parameters.saveRoot)
        {
            std::error_code error;
            const auto absolute = std::filesystem::absolute(*parameters.saveRoot, error);
            auto path = error ? *parameters.saveRoot : absolute.lexically_normal();
            const auto utf8 = path.make_preferred().u8string();
            destination = "，落盘到 ";
            destination.append(reinterpret_cast<const char *>(utf8.data()), utf8.size());
        }
        while (true)
        {
            Q_EMIT this->logMessage(std::format("开始采集（累积 {} 秒）{}", parameters.accumSec, destination));
            const auto framed = co_await RunAwaiter<DAQFamily>{lock, *this, parameters};
            if (framed.empty())
            {
                Q_EMIT this->logMessage("采集失败 / 设备断开 / 已取消");
                co_return;
            }
        }
    }

    // [Handle 收包线程] 原样交给同步 feed/assemble，视图的寿命由本次收包回调限定。
    std::optional<DAQCollector::Feed> onStream(std::span<const unsigned char> raw, RxTime) final
    {
        return raw;
    }

    std::unique_ptr<DeviceCoro> testCoro_;
};
