#include <vector>
#include <optional>
#include <chrono>
#include <type_traits>
#include <QMetaType>
#include <QCoreApplication>
#include <QByteArray>
#include "DeviceCoro.h"
#include "FamilyBase.h"
#include "HandleBase.h"
#include "RunBase.h"
#include "DAQFamily/DAQDevice.h"
#include "GMBFamily/GMBDevice.h"
#include "OthFamily/OthDevice.h"
#include "DAQFamily/DAQFrames.h"
static_assert(FamilyLike<GMBFamily>);
static_assert(FamilyLike<DAQFamily>);
namespace {
// 在不构造设备或调用 begin 的情况下检查模板入口，避免错误延后到构造体或回调转换。
class ContractCollectorBase : public Collector<int> {};
class OtherCollectorBase : public Collector<int> {};
template<class Base>
class ContractCollector : public Base
{
public:
    template<class Storage = ContractCollector>
    [[nodiscard]] std::shared_ptr<Storage> makeSelf() const
    {
        return std::make_shared<Storage>();
    }
    bool settled() const override { return false; }
    std::vector<std::vector<unsigned char>> buildStart() const override { return {}; }
    int timeoutMs() const override { return 1; }
private:
    void onFeed(const int &, RxTime) override {}
};
using MatchingCollector = ContractCollector<ContractCollectorBase>;
using ForeignCollector = ContractCollector<OtherCollectorBase>;
using ContractFamily = FamilyBase<ContractCollectorBase>;
template<class C, class F>
concept CanNameCollectingDevice = requires { typename CollectingFamilyDevice<Handle<int, int>, C, F>; };
static_assert(CollectorLike<MatchingCollector> && CollectorLike<ForeignCollector>);
static_assert(CanNameCollectingDevice<MatchingCollector, ContractFamily>);
// 相同 Params 不能替代族归属；相同族归属也不能替代精确请求类型。
static_assert(!CanNameCollectingDevice<ForeignCollector, ContractFamily>);
static_assert(!CanNameCollectingDevice<MatchingCollector, FamilyBase<OtherCollectorBase>>);
static_assert(!CanNameCollectingDevice<ContractCollectorBase, ContractFamily>);
static_assert(!CanNameCollectingDevice<int, ContractFamily>);
static_assert(!CanNameCollectingDevice<MatchingCollector, int>);

static_assert(CollectorLike<OthCollector> && std::is_final_v<OthCollector>);
using ManualHandle = Handle<int, int>;
using ManualDevice = OthDevice<ManualHandle>;
static_assert(std::derived_from<ManualDevice, FamilyDevice<Device<ManualHandle, OthCollector>, OthFamily>>);
template<class T>
concept CanStartOth = requires(T &device, std::shared_ptr<const OthCollector> prototype) {
    device.start(prototype, {}, {});
};
static_assert(!CanStartOth<ManualDevice>);
template<class T>
concept CanBorrowDevice = requires(T &&device) { std::forward<T>(device).deviceView(); };
static_assert(CanBorrowDevice<ManualDevice &> && !CanBorrowDevice<ManualDevice>);
}
using ProbeRange = LinearMapping<100.0, 25.0, 1>;
using Frame = WindProfileFrame<ProbeRange>;
static_assert(std::is_same_v<RxTime, std::chrono::system_clock::time_point>);
static_assert(std::is_convertible_v<const Frame &, const RxTime &>);
static_assert(!std::is_copy_constructible_v<DeviceLock>);
int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    if (!QMetaType::fromType<WorldModel>().isValid()
        || !QMetaType::fromType<PanTiltModel>().isValid()) return 37;
    const OthCollector prototype;
    const auto attempt = prototype.makeSelf();
    if (!attempt || !attempt->settled() || !attempt->feed({}, RxTime{})
        || !attempt->buildStart().empty() || !attempt->buildStop().empty() || attempt->timeoutMs() != NoWatchdogMs)
        return 2;
    const auto now = std::chrono::system_clock::now();
    Frame frame{now, 1.0};
    frame[0] = LinAlg::Vec3{1,2,3};
    if (frame.start() != 100.0 || frame != now) return 1;
    return 0;
}
