#pragma once
#include <memory>
#include <vector>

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

// 型号的手动收发经过公共 Device；任务从 OthFamily 的接口进入并被拒收。
template <HandleLike HandleT>
class OthDevice : public FamilyDevice<Device<HandleT, OthCollector>, OthFamily>
{
    using DeviceT = Device<HandleT, OthCollector>;
    using DeviceT::start;

protected:
    using FamilyDevice<DeviceT, OthFamily>::FamilyDevice;

public:
    using OthFamily::stop;

private:
    // 主动关闭的型号命令由型号自己的关闭通知处理。
    [[nodiscard]] std::vector<std::vector<unsigned char>> stopCommands() const final { return {}; }
};

static_assert(FamilyLike<OthFamily> && StationaryObject<OthFamily>);
static_assert(StationaryObject<OthDevice<Handle<int, int>>>);
