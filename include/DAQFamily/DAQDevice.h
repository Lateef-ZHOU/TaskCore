#pragma once
#include "ObjectPolicy.h"
#include <string>
#include <format>
#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <system_error>
#include <utility>

#include "DAQFamily/DAQCollector.h"          // DAQCollector 与不可变请求参数
#include "DeviceCoro.h"           // DeviceCoro / RunAwaiter（测试采集协程）
#include "DeviceBase.h" // DeviceBase / Device<H,C>
#include "FamilyBase.h" // FamilyBase / FamilyDevice（族接口与共同实现）
#include "RunBase.h"    // DoneFn<C> / DeviceLock / CollectorLike

// 采集卡族定义标准能力；纯 C++ 旁支，不继承 QObject（唯一 QObject 来自末端继承的 Handle）。
// 模板层同时继承具体 Device 与本类；编排只持族引用，通过 deviceView() 使用锁，不认识具体 Handle 或 Collector。
// Collector 在收包线程收齐末包时完成标准处理；主线程发显示信号、提交独立线程保存，并反演风廓线。
// 请求为采集参数（协程按卡保存），账本元素为 DAQCollector；begin / stop / deviceView() 由 FamilyBase 声明。
class DAQFamily : public FamilyBase<DAQCollector>, protected DAQParamsKey
{
public:

    // pcap 读取政策：批量收谱采用 100 ms 读取超时与 4 MB 内核缓冲，具体帧尺寸由型号定义。
    // 缓冲可容纳的帧数随型号变化，不保证固定帧数或不丢包。末包解析与拟合占住收包线程期间，
    // 新到报文仍需缓冲；正常等待链在完成后才发下一请求，但看门狗可能在处理期间重试。
    // 因此时限需要涵盖收包及处理耗时，大帧、多卡下的余量需实测。
    static constexpr std::chrono::milliseconds kPcapReadTimeout{100};
    static constexpr int kPcapKernelBufferBytes = 4 * 1024 * 1024;

    // 校验本型号的采集预参，实参由协程在下单前填写：累积时间超出本型号范围时返回空并记录原因；不造原型、不发令。
    // 这是签发采集原型 的唯一入口：型号以 *this 出示通行证。任务与单卡测试在发令前调用，为空即拒绝启动。
    [[nodiscard]] virtual std::shared_ptr<DAQCollector> paramsFor(int accumSec) const = 0;

    // 每张卡独立持有目录和开关。关保存只影响后续下单，保留选中的目录。
    [[nodiscard]] const std::filesystem::path &saveDirectory() const noexcept { return saveDirectory_; }
    [[nodiscard]] bool saving() const noexcept { return saving_; }
    void setSaveDirectory(std::filesystem::path directory)
    {
        saveDirectory_ = std::move(directory);
        if (saveDirectory_.empty()) saving_ = false;
    }
    void setSaving(bool enabled) noexcept { saving_ = enabled && !saveDirectory_.empty(); }

    // 逐帧填写原型，begin 和看门狗的 makeSelf 复制同一份快照。旧桌面入口可提供本次运行的目录。
    [[nodiscard]] DAQCollector::Runtime paramsForCollector(std::optional<WorldModel> pose, std::string session,
        bool sync, const std::optional<std::filesystem::path> &desktopRoot) const
    {
        return {std::move(pose), saving_ ? std::optional{saveDirectory_} : desktopRoot, std::move(session), sync};
    }

protected:
    ~DAQFamily() override = default;

private:
    std::filesystem::path saveDirectory_;
    bool saving_ = false;
};

// 模板层继承具体 Device 与族基：Device 按参数造斗；本层提供单卡测试与收包入口。
// 具体官邸消费完成帧，向各自的图页发布结果。
template <HandleLike HandleT, DAQCollectorLike CollectorT>
class DAQDevice : public FamilyDevice<HandleT, CollectorT, DAQFamily>
{
    using Base = FamilyDevice<HandleT, CollectorT, DAQFamily>;
protected:
    ~DAQDevice() override = default;
    using Base::start; // 对外经 begin 核对签发型号后才装入运行槽。

    [[nodiscard]] std::shared_ptr<DAQCollector> parametersForModel(const int accumSec) const
    {
        return std::make_shared<CollectorT>(static_cast<const DAQParamsKey &>(*this), accumSec);
    }

    DAQDevice(const std::string &name, const std::string &subtitle, QObject *parent)
        : Base(name, subtitle, parent) {}

    // 本层的访问源是测试协程：它借用设备锁和等待器，先于 Device 层撤销。
    void PreDestruction() noexcept override
    {
        static_assert(LifecycleLayer<DAQDevice, decltype(&DAQDevice::PreDestruction), HandleBase>);
        cancelTest();
        Base::PreDestruction();
    }

public:
    [[nodiscard]] bool begin(std::shared_ptr<const DAQCollector> prototype, DoneFn<DAQCollector> done,
                             const std::shared_ptr<const DeviceLock> &lock) final
    {
        return Base::start(std::dynamic_pointer_cast<const CollectorT>(std::move(prototype)), std::move(done), lock);
    }

    void stop(const std::shared_ptr<const DeviceLock> &lock) final { Device<HandleT, CollectorT>::stop(lock); }

    // ── 采集测试（设备页的两个按钮）：只占本卡的锁，循环采集直到停止 ─────────────────────
    // 没有云台：朝向传空、同步位恒假，触发不了风廓线反演。同一时刻只跑一个测试；与编排的互斥由设备锁
    // 天然保证，UI 不做门控。
    // 官邸交入设置与会话名快照；族层不决定文件命名格式。目录由官邸转换为 std::filesystem::path。
    // 有外部接收者时，同一张单卡订单的只读结果和保存目录交给它，避免桌面与 HTTP 重复落盘。
    using TestFrameSink = std::function<void(const CollectorT &, const std::optional<std::filesystem::path> &)>;
    void startTest(const int accumSec, const bool save, std::filesystem::path folder, std::string sessionDir,
                   TestFrameSink sink = {})
    {
        if (testCoro_ && !testCoro_->done())
        {
            Q_EMIT this->logMessage("测试正在进行中");
            return;
        }
        std::optional<std::filesystem::path> saveRoot;
        if (save)
        {
            if (folder.empty())
            {
                Q_EMIT this->logMessage("选中的不是本机目录，未启动采集");
                return;
            }
            saveRoot = std::move(folder);
        }
        // 没有云台：朝向为空、同步位恒假；参数不合本型号即不起协程。
        auto parameters = this->paramsFor(accumSec);
        if (!parameters)
            return;
        // 裸 new 刻意：make_unique 走转发必索 move（DeviceCoro 不可动），prvalue 直构保证省略。
        // 锁请求交给准备模块（promise 的构造函数）：本卡只占自己这一台。
        auto lock = std::make_unique<DeviceLock>("设备控制");
        testCoro_.reset(new DeviceCoro(runTest(std::move(lock), {*this}, std::move(parameters),
                                              std::move(saveRoot), std::move(sessionDir), accumSec, std::move(sink))));
        if (testCoro_->done())
            testCoro_.reset();
    }
    // 预析构及停止按钮共用；取消时设备各层仍在，等待器可安全撤单。
    void cancelTest() noexcept { testCoro_.reset(); }

private:
    // 测试采集协程：取令牌 → 每轮交等待器一份采集参数，经 begin 启动；
    // 完成帧由设备自行消费；会话目录名取自启动时交入的参数，各轮共用。
    DeviceCoro runTest(std::shared_ptr<DeviceLock> lock, DeviceCoro::DeviceList, std::shared_ptr<DAQCollector> parameters,
                       std::optional<std::filesystem::path> desktopRoot, std::string session, int accumSec, TestFrameSink sink)
    {
        if (!lock) co_return;
        while (true)
        {
            parameters->runtime = this->paramsForCollector(std::nullopt, session, false, desktopRoot);
            auto message = std::format("开始采集（累积 {} 秒）", accumSec);
            if (const auto &root = parameters->runtime.saveRoot) {
                std::error_code error;
                auto path = std::filesystem::absolute(*root, error);
                if (error) path = *root;
                const auto utf8 = path.lexically_normal().make_preferred().u8string();
                message += "，落盘到 ";
                message.append(reinterpret_cast<const char *>(utf8.data()), utf8.size());
            } else message += "，不落盘";
            Q_EMIT this->logMessage(message);
            auto output = sink ? std::exchange(parameters->runtime.saveRoot, std::nullopt) : std::nullopt;
            RunAwaiter<DAQFamily>::Requests requests{{parameters, *this}};
            const auto framed = co_await RunAwaiter<DAQFamily>{lock, std::move(requests)};
            if (framed.empty())
            {
                Q_EMIT this->logMessage("采集失败 / 设备断开 / 已取消");
                co_return;
            }
            if (sink) sink(static_cast<const CollectorT &>(*framed.front().front()), output);
        }
    }

    // [Handle 收包线程] 原样交给同步 feed/assemble，视图的寿命由本次收包回调限定。
    std::optional<DAQCollector::Feed> onStream(std::span<const unsigned char> raw, RxTime) final
    {
        return raw;
    }

    std::unique_ptr<DeviceCoro> testCoro_;
};

static_assert(RestrictedStationaryObject<DAQFamily>);
