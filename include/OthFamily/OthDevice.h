#pragma once
#include <memory>
#include <string>
#include <QObject>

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
class OthDevice : public FamilyDevice<DeviceEndpoint<HandleT>, OthFamily>
{
protected:
    OthDevice(const std::string &name, const std::string &detail, QObject *parent)
        : FamilyDevice<DeviceEndpoint<HandleT>, OthFamily>(name, detail, parent)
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
};

static_assert(FamilyLike<OthFamily> && StationaryObject<OthFamily>);
static_assert(StationaryObject<OthDevice<Handle<int, int>>>);
