#pragma once
#include <memory>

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

protected:
    ~OthFamily() override = default;
};

// 型号的手动收发经过公共 Device；任务从 OthFamily 的接口进入并被拒收。
template <HandleLike HandleT>
class OthDevice : public FamilyDevice<Device<HandleT, OthCollector>, OthFamily>
{
    using DeviceT = Device<HandleT, OthCollector>;
    using DeviceT::start;

protected:
    using FamilyDevice<DeviceT, OthFamily>::FamilyDevice;
    ~OthDevice() override = default;

public:
    using OthFamily::stop;
};

static_assert(FamilyLike<OthFamily> && RestrictedStationaryObject<OthFamily>);
static_assert(RestrictedStationaryObject<OthDevice<Handle<int, int>>>);
