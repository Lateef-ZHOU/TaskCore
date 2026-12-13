#pragma once
#include <string>
#include <algorithm>
#include <format>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>
#include <QDir>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVariantMap>
#include "DeviceCoro.h"
#include "ObjectPolicy.h"
#include "RunBase.h"
#include "DAQFamily/AcqSaver.h"
#include "DAQFamily/DAQDevice.h"
#include "GMBFamily/GMBDevice.h"

// 一次任务通知的值快照；显示字段只依赖本次通知携带的数据。
struct TaskRunState final
{
    Q_GADGET
    Q_PROPERTY(bool running READ running CONSTANT)
    Q_PROPERTY(QString phaseText READ phaseText CONSTANT)
    Q_PROPERTY(QString beamText READ beamText CONSTANT)
    Q_PROPERTY(QString deliveredText READ deliveredText CONSTANT)
    Q_PROPERTY(QString scopeText MEMBER scopeText CONSTANT)
    Q_PROPERTY(QString sinceText READ sinceText CONSTANT)
    Q_PROPERTY(int currentBeam MEMBER currentBeam CONSTANT)

public:
    enum class Phase { Idle, Preparing, Moving, Acquiring };
    Phase phase = Phase::Idle;
    int currentBeam = -1;
    int beamCount = 0;
    int delivered = 0;
    QString scopeText = QStringLiteral("—");
    std::optional<RxTime> startedAt;

    [[nodiscard]] bool running() const noexcept { return phase != Phase::Idle; }
    [[nodiscard]] QString phaseText() const
    {
        switch (phase)
        {
        case Phase::Idle: return QStringLiteral("空闲");
        case Phase::Preparing: return QStringLiteral("准备中");
        case Phase::Moving: return QStringLiteral("转台前往");
        case Phase::Acquiring: return QStringLiteral("采集中");
        }
        return {};
    }
    [[nodiscard]] QString beamText() const
    {
        return currentBeam >= 0 && beamCount > 1
            ? QStringLiteral("第 %1/%2 束").arg(currentBeam + 1).arg(beamCount) : QString{};
    }
    [[nodiscard]] QString deliveredText() const
    {
        return delivered > 0 ? QStringLiteral("%1 次").arg(delivered) : QStringLiteral("—");
    }
    [[nodiscard]] QString sinceText() const
    {
        if (!startedAt) return QStringLiteral("—");
        const auto seconds = std::chrono::floor<std::chrono::seconds>(*startedAt);
        return QString::fromStdString(std::format("{:%F %T}", std::chrono::current_zone()->to_local(seconds)));
    }
};
static_assert(ValueObject<TaskRunState>);

// 任务族基只管理设备登记、启动校验、协程及运行状态。
// 可编辑设置由 QML 官邸持有，启动时一次传入；运行期间不回读界面。
// 设备退出时同步收回协程并移出候选；任务末端析构首句 cancelRun()。
// 任务及登记设备均归主线程；登记、启停和销毁在主线程执行，调用期间不泵事件。
// 协程执行中会同步发出日志和进度通知；接收槽不得直接重入启停或销毁当前任务，
// 需要这些操作时应排队到主线程，待当前调用返回、协程挂起或结束后执行。
class TaskBase : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QString displayName READ displayName CONSTANT)
    Q_PROPERTY(QString subtitle READ subtitle CONSTANT)
    Q_PROPERTY(QVariantMap settingsParameters READ settingsParameters CONSTANT)
    Q_PROPERTY(int beamCount READ beamCount CONSTANT)

public:
    struct Card
    {
        DAQFamily &device;
        std::shared_ptr<DAQCollector> prototype; // 各束下单前填写实参。
    };
    using Cards = std::vector<Card>;
    explicit TaskBase(QObject *parent = nullptr) : QObject(parent) {}

    [[nodiscard]] virtual QString displayName() const = 0;
    [[nodiscard]] virtual QString subtitle() const = 0;
    [[nodiscard]] virtual int beamCount() const noexcept = 0;

    // 创建参数只交默认值与边界，不保存表单的当前值。
    [[nodiscard]] static QVariantMap settingsParameters()
    {
        return {{"settleMin", kSettleMin}, {"settleMax", kSettleMax}, {"settleDefault", kSettleMin},
                {"accumMin", 1}, {"accumMax", 3600}, {"accumDefault", 1},
                {"speedMin", 0.1}, {"speedMax", 360.0}, {"speedDefault", 10.0}, {"saveDirDefault", QUrl::fromLocalFile(QDir::currentPath())}};
    }

    // 任务只登记族对象身份；运行参数由任务官邸按次提交。
    // 云台族基不是 QObject：QML 交入设备对象本身，在此交叉转换验族，非云台拒收。
    Q_INVOKABLE bool addGimbal(QObject *object)
    {
        if (!dynamic_cast<GMBFamily *>(object) || std::ranges::find(gimbals_, object) != gimbals_.end()) return false;
        gimbals_.push_back(object);
        // destroyed 时族基子对象已析构，此处只比较指针；运行借用已由设备预析构的锁铃收回。
        connect(object, &QObject::destroyed, this, [this, object] {
            cancelRun();
            std::erase(gimbals_, object);
            Q_EMIT deviceRemoved(object);
            refreshRunState();
        });
        return true;
    }
    // 采集卡族基同样不是 QObject：QML 交入设备对象本身，在此交叉转换验族，非采集卡拒收。
    Q_INVOKABLE bool addCard(QObject *object)
    {
        if (!dynamic_cast<DAQFamily *>(object) || std::ranges::find(cards_, object) != cards_.end()) return false;
        cards_.push_back(object);
        // destroyed 时族基子对象已析构，此处只比较指针；运行借用已由设备预析构的锁铃收回。
        connect(object, &QObject::destroyed, this, [this, object] {
            cancelRun();
            std::erase(cards_, object);
            Q_EMIT deviceRemoved(object);
            refreshRunState();
        });
        return true;
    }

    // 供启停准入及挂起后的刷新使用；协程执行中的进度通知直接携带阶段。
    [[nodiscard]] bool running() const { return starting_ || (coro_ && !coro_->done()); }
    [[nodiscard]] std::optional<RxTime> startedAt() const { return startedAt_; }

public Q_SLOTS:
    bool start(QObject *gimbal, const QList<QObject *> &cards, QList<double> worldAzimuths,
               const double worldElevation, const int accumSec, const int settleSec,
               const bool save, const QUrl &folder, const double panSpeed, const double tiltSpeed)
    {
        if (running()) { Q_EMIT logMessage("任务正在进行中"); return false; }
        // 先按身份查登记，只对已登记的活对象交叉转换：调用方可能交来已退场设备的旧指针。
        auto *gmb = std::ranges::find(gimbals_, gimbal) != gimbals_.end() ? dynamic_cast<GMBFamily *>(gimbal) : nullptr;
        if (!gmb) {
            Q_EMIT logMessage("没有可用的已登记转台"); return false;
        }
        // 停稳与速度在启动时固定；启动预检构造完整云台参数集合，协程不再接受未验证的原始目标。
        Cards picked;
        QStringList scope{QString::fromStdString(gmb->deviceView().displayName + " · " + gmb->deviceView().subtitle)};
        for (auto *object : cards)
        {
            auto *card = std::ranges::find(cards_, object) != cards_.end() ? dynamic_cast<DAQFamily *>(object) : nullptr;
            if (!card
                || std::ranges::any_of(picked, [card](const auto &entry) { return &entry.device == card; })) {
                Q_EMIT logMessage("采集卡未登记或重复选择，任务未启动"); return false;
            }
            auto parameters = card->paramsFor(accumSec);
            if (!parameters) return false;
            picked.emplace_back(*card, std::move(parameters));
            const auto &device = card->deviceView();
            scope << QString::fromStdString(device.displayName + " · " + device.subtitle);
        }
        if (picked.empty()) { Q_EMIT logMessage("至少选一张采集卡"); return false; }
        if (settleSec < kSettleMin || settleSec > kSettleMax) {
            Q_EMIT logMessage("停稳等待超出范围，任务未启动"); return false;
        }
        std::optional<std::filesystem::path> saveRoot;
        if (save) {
            const auto localFolder = folder.toLocalFile();
            if (!folder.isValid() || !folder.isLocalFile() || localFolder.isEmpty()) {
                Q_EMIT logMessage("保存目录不是有效的本机目录，任务未启动"); return false;
            }
            saveRoot = std::filesystem::path(QDir(localFolder).path().toStdU16String());
        }
        if (worldAzimuths.size() != beamCount() || !std::isfinite(worldElevation)
            || !std::all_of(worldAzimuths.cbegin(), worldAzimuths.cend(), [](double az) { return std::isfinite(az); }))
        {
            Q_EMIT logMessage("世界角参数无效：束数不符或角度不是有限数");
            return false;
        }
        std::vector<Target> targets;
        targets.reserve(worldAzimuths.size());
        for (const double azimuth : worldAzimuths)
        {
            const auto pose = gmb->gimbalOf(WorldModel(azimuth, worldElevation));
            auto parameters = gmb->paramsFor(pose,
                std::chrono::seconds(settleSec), panSpeed, tiltSpeed);
            if (!parameters) return false;
            targets.push_back({std::format("转台 前往 (水平 {:.2f}°, 俯仰 {:.2f}°)...", pose.pan(), pose.tilt()),
                               std::move(parameters)});
        }
        DeviceCoro::DeviceList lockDevices{gmb->deviceView()};
        for (const auto &request : picked) lockDevices.emplace_back(request.device.deviceView());
        auto lock = std::make_unique<DeviceLock>(displayName().toStdString());
        phase_ = Phase::Preparing;
        beam_ = -1;
        delivered_ = 0;
        scopeText_ = scope.join(QStringLiteral("；"));
        // DeviceCoro 不可移动，同类型 prvalue 直接构造；不能用 make_unique 转发。
        starting_ = true;
        coro_.reset(new DeviceCoro(run(std::move(lock), std::move(lockDevices), *gmb, std::move(picked),
                                      std::move(targets), std::move(saveRoot))));
        starting_ = false;
        if (coro_->done())
            coro_.reset();
        refreshRunState();
        return running();
    }
    void stop()
    {
        if (!running()) { Q_EMIT logMessage("没有在跑的任务"); return; }
        cancelRun();
        Q_EMIT logMessage("任务已停止");
        refreshRunState();
    }

Q_SIGNALS:
    void logMessage(const std::string &text) const;
    void deviceRemoved(QObject *device);
    void runChanged(TaskRunState state);

protected:
    struct Target
    {
        std::string message; // 预检时生成该束的定位日志
        std::shared_ptr<GMBCollector> parameters;
    };

    // 排队收尾在执行时读取当前协程；若已重启，发送新任务此时的进度。
    void refreshRunState()
    {
        Q_EMIT runChanged(running() ? activeState() : TaskRunState{});
    }
    // 启动预检已按束构造并验证全部云台参数；协程只接受有效参数集合，不再重复构造或校验。
    virtual DeviceCoro run(std::shared_ptr<DeviceLock>, DeviceCoro::DeviceList, GMBFamily &gimbal, Cards cards,
                          std::vector<Target> targets,
                          std::optional<std::filesystem::path>) = 0;

    // 本函数只重置协程持有者，不额外发通知；取消链可同步恢复协程收尾、撤单并产生日志或通知。
    // 末端析构在自己的成员拆除前调用。
    // 仅在协程已挂起或结束时调用，不得从协程执行中的同步通知槽进入。
    void cancelRun() noexcept { coro_.reset(); }
    [[nodiscard]] RxTime beginSession() { return startedAt_.emplace(std::chrono::system_clock::now()); }
    void completeBeam() noexcept { ++delivered_; }
    // 只构造等待器，共用本帧的锁/取消入口；co_await 和失败出口在每个具体协程内。
    [[nodiscard]] RunAwaiter<GMBFamily> moveTo(const std::shared_ptr<DeviceLock> &lock,
        GMBFamily &gimbal, const Target &order, const int beam)
    {
        step(beam, Phase::Moving, order.message);
        return RunAwaiter<GMBFamily>{lock, {{order.parameters, gimbal}}};
    }
    [[nodiscard]] RunAwaiter<DAQFamily> acquireAt(const std::shared_ptr<DeviceLock> &lock,
        const GMBFamily &gimbal, const Cards &cards, const RunAwaiter<GMBFamily>::Requests &moved,
        const int beam, const std::optional<std::filesystem::path> &saveRoot, const RxTime sessionTime, const bool sync)
    {
        const auto measured = moved.front().front()->measured();
        const auto world = measured ? std::optional{gimbal.worldOf(*measured)} : std::nullopt;
        // 每束复用启动时逐卡签发的预参，begin 同步复制本次实参，保存目录由该卡身份和本次会话时间决定。
        RunAwaiter<DAQFamily>::Requests requests;
        requests.reserve(cards.size());
        for (const auto &[device, prototype] : cards)
        {
            const auto name = dynamic_cast<const QObject &>(device).objectName().toStdString();
            prototype->runtime = device.paramsForCollector(world, AcqSaver::sessionDir(name, sessionTime), sync, saveRoot);
            requests.push_back({prototype, device});
        }
        const auto saving = std::ranges::count_if(cards, [](const Card &card) { return card.prototype->runtime.saveRoot.has_value(); });
        step(beam, Phase::Acquiring, std::format("{} 张卡同时采集{}...", cards.size(),
            saving == 0 ? "（不落盘）" : std::size_t(saving) == cards.size() ? "（落盘）" : "（部分落盘）"));
        return RunAwaiter<DAQFamily>{lock, std::move(requests)};
    }

private:
    using Phase = TaskRunState::Phase;
    void step(const int beam, const Phase phase, const std::string &message)
    {
        beam_ = beam;
        phase_ = phase;
        Q_EMIT logMessage(message);
        Q_EMIT runChanged(activeState());
    }
    [[nodiscard]] TaskRunState activeState() const
    {
        return {phase_, beam_, beamCount(), delivered_, scopeText_, startedAt_};
    }

    static constexpr int kSettleMin = 2, kSettleMax = 600;
    // 登记表只存设备的 QObject 身份：机制对象先同步撤单，再由 QObject::destroyed 移除身份；
    // 两族族基与设备是同一对象，destroyed 时族基已析构，登记表只作指针比较、不解引用。
    std::vector<QObject *> gimbals_;
    std::vector<QObject *> cards_;
    int beam_ = -1, delivered_ = 0;
    Phase phase_ = Phase::Idle;
    QString scopeText_;
    std::optional<RxTime> startedAt_;
    bool starting_ = false; // 试锁及同步启动期间，允许同步通知回读 running()。
    std::unique_ptr<DeviceCoro> coro_; // 最先析构，覆盖基类自身状态的寿命。
};

// 临时例外：任务生命周期用例仍通过 unique_ptr<TaskBase> 销毁挂起的具体任务。
// 收口后将此处换回 StationaryObject<TaskBase>；见主程序待办「TaskBase 的公开析构」。
static_assert(!StationaryObject<TaskBase> && std::is_abstract_v<TaskBase>
    && std::is_destructible_v<TaskBase> && std::has_virtual_destructor_v<TaskBase>
    && !std::is_copy_constructible_v<TaskBase> && !std::is_move_constructible_v<TaskBase>
    && !std::is_copy_assignable_v<TaskBase> && !std::is_move_assignable_v<TaskBase>);
