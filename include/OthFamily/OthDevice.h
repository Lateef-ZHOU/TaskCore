#pragma once
#include <memory>
#include <string>
#include <QObject>
#include <QString>
#include <QVariant>

#include "FamilyBase.h"
#include "ObjectPolicy.h"
#include "OthFamily/OthCollector.h"

// 族接口统一拒收任务；撤单也不干预任何型号的手动控制。
class OthFamily : public FamilyBase<OthCollector>
{
public:
    [[nodiscard]] bool begin(std::shared_ptr<const OthCollector>, DoneFn<OthCollector>,
                             const std::shared_ptr<const DeviceLock> &) final { return false; }
    void stop(const std::shared_ptr<const DeviceLock> &) final {}
};

// 手动设备沿用传输与锁。在族接口拒收任务，手动命令和收包仍由型号实现。
template <HandleLike HandleT>
class OthDevice : public HandleT, public FamilyDevice<DeviceBase, OthFamily>
{
protected:
    OthDevice(const std::string &name, const std::string &detail, QObject *parent)
        : HandleT(parent), FamilyDevice<DeviceBase, OthFamily>(name, detail)
    {
        QObject::connect(this, &HandleT::connectionChanged, this, [this](HandleCore::ResourcePhase phase) {
            if (phase == HandleCore::ResourcePhase::AboutToRelease)
                this->dropLock();
        });
    }

    void PreDestruction() noexcept override
    {
        HandleT::close();
        DeviceBase::PreDestruction();
    }

public:
    // Qt 属性边界：无效 QVariant 表示未占用，QString（含空串）表示占用。
    [[nodiscard]] QVariant qmlHolder() const
    {
        const auto owner = holder();
        return owner ? QVariant(QString::fromStdString(*owner)) : QVariant();
    }

    // 层级不变量：加锁的前提是 Handle 已激活。公开：设备页据此显示连接状态。
    [[nodiscard]] bool isOpen() const noexcept final { return HandleT::isOpen(); }

    using DeviceBase::handleView;
    [[nodiscard]] const HandleBase &handleView() const & noexcept final { return *this; }
};

static_assert(FamilyLike<OthFamily> && StationaryObject<OthFamily>);
static_assert(StationaryObject<OthDevice<Handle<int, int>>>);
