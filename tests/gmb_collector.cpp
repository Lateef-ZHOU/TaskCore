#include <vector>
#include <algorithm>
#include "GMBFamily/GMBDevice.h"
#include <QtLogging>
#include <chrono>
#include <thread>
#include <type_traits>
#include <utility>

namespace {
void require(bool ok, const char *why) { if (!ok) qFatal("%s", why); }

// 只提供测试型号的参数入口与命令，不替换生产时钟或驻留判据。
struct TestKey : GMBParamsKey {};
struct TestModel
{
    static constexpr double tolerance = 0.1;
    static constexpr int timeoutMs = 10000;
    static std::vector<std::vector<unsigned char>> startOf(const GMBMotion &) { return {{'s', 't', 'a', 'r', 't'}}; }
    static std::vector<std::vector<unsigned char>> stopOf() { return {{'s', 't', 'o', 'p'}}; }
};
class TestCollector final : public GMBCollector
{
public:
    explicit TestCollector(const GMBMotion &input)
        : GMBCollector(TestModel::tolerance), parameters(input) {}
    const GMBMotion parameters;
    template<class Storage = TestCollector>
    [[nodiscard]] std::shared_ptr<Storage> makeSelf() const
    {
        return std::make_shared<Storage>(parameters);
    }

    [[nodiscard]] std::vector<std::vector<unsigned char>> buildStart() const override { return TestModel::startOf(parameters); }
    [[nodiscard]] static std::vector<std::vector<unsigned char>> buildStop() { return TestModel::stopOf(); }
    [[nodiscard]] int timeoutMs() const override { return TestModel::timeoutMs; }
private:
    const GMBMotion &motion() const & noexcept override { return parameters; }
};
template<class C> concept HasPublicClock = requires { typename C::Clock; };
template<class C> concept HasTargetGetter = requires(const C &c) { c.target(); };
template<class C> concept CanFeedConst = requires(const C &c, const PanTiltModel &pose) { c.feed(pose, RxTime{}); };
template<class C> concept CanReadMeasured = requires(C &&c) { std::forward<C>(c).measured(); };
static_assert(CanReadMeasured<TestCollector &> && CanReadMeasured<const TestCollector &>
              && CanReadMeasured<TestCollector> && CanReadMeasured<const TestCollector>);
static_assert(std::is_same_v<decltype(std::declval<TestCollector &>().measured()), std::optional<PanTiltModel>>);
static_assert(std::is_same_v<decltype(std::declval<const TestCollector &>().measured()), std::optional<PanTiltModel>>);
template<class P> concept HasTarget = requires(const P &p) { p.parameters.target; };
static_assert(!HasTarget<GMBCollector> && HasTarget<TestCollector>);
template<class C> concept HasStaticStop = requires { C::buildStop(); };
static_assert(!HasStaticStop<GMBCollector> && HasStaticStop<TestCollector>);
static_assert(GMBCollectorLike<TestCollector>);
using ProbeHandle = Handle<int, int>;
static_assert(RestrictedStationaryObject<GMBDevice<ProbeHandle, TestCollector>>);
static_assert(std::derived_from<GMBDevice<ProbeHandle, TestCollector>,
                                CollectingFamilyDevice<ProbeHandle, TestCollector, GMBFamily>>);
static_assert(!HasPublicClock<TestCollector> && !HasTargetGetter<TestCollector> && !CanFeedConst<TestCollector>);
static_assert(!std::is_copy_constructible_v<TestCollector> && !std::is_move_constructible_v<TestCollector>
              && !std::is_copy_assignable_v<TestCollector> && !std::is_move_assignable_v<TestCollector>);
static_assert(std::is_destructible_v<TestCollector> && TestCollector::kMinHold == std::chrono::seconds(2));
}

int main()
{
    const TestKey key;
    const PanTiltModel target(10, 20), inside(10.05, 20.02), outside(30, 40);
    const auto hold = GMBCollector::kMinHold;
    const GMBMotion parameters(key, target, hold, 10, 5);
    TestCollector stopped(parameters), reentered(parameters);
    auto startCommands = stopped.buildStart();
    auto stopCommands = TestCollector::buildStop();
    startCommands.front().front() = 0xff;
    stopCommands.front().clear();
    require(stopped.buildStart() == TestModel::startOf(parameters)
            && TestCollector::buildStop() == TestModel::stopOf(),
            "returned command bytes aliased the collector cache");
    TestCollector minimum(GMBMotion(key, target, std::chrono::milliseconds(0), 10, 5));
    TestCollector longer(GMBMotion(key, target, hold + std::chrono::seconds(1), 10, 5));
    const RxTime at{std::chrono::seconds(100000)};
    // measured 返回当前观测的值快照；此处在同一线程先写后读，不与 feed 并发。
    const auto observation = stopped.measured();
    require(!observation, "initial borrowed observation is not empty");
    require(!stopped.measured() && !stopped.settled(), "new attempt already has observations");
    require(!stopped.feed(target, at) && !reentered.feed(target, at) && !minimum.feed(target, at)
            && !longer.feed(target, at), "first in-range sample completed before hold elapsed");
    const auto afterFeed = stopped.measured();
    require(afterFeed && std::ranges::max(PanTiltModel::axisDistances(*afterFeed, target)) == 0.0,
            "measured did not return the current observation");
    require(!reentered.feed(outside, at), "out-of-range sample completed an unfinished attempt");

    std::this_thread::sleep_for(hold + std::chrono::milliseconds(100));
    require(!stopped.settled() && !reentered.settled(), "elapsed time alone completed an attempt");
    // 与 Device 看门狗一致：只复制参数构造新尝试，不能继承观测和已开始的驻留区间。
    const auto next = stopped.makeSelf();
    auto &retry = *next;
    require(!retry.measured() && !retry.settled()
            && retry.parameters.target.pan() == target.pan() && retry.parameters.target.tilt() == target.tilt()
            && retry.parameters.hold == hold && retry.parameters.panSpeed == 10
            && retry.parameters.tiltSpeed == 5 && retry.buildStart() == stopped.buildStart()
            && retry.timeoutMs() == stopped.timeoutMs(),
            "retry copied observations or lost request parameters");
    require(!retry.feed(inside, at) && !reentered.feed(inside, at), "retry or reentry retained the old hold interval");
    require(minimum.feed(inside, at) && !longer.feed(inside, at), "minimum or configured hold changed");
    require(stopped.feed(inside, at), "fresh in-range report did not complete elapsed attempt");
    const auto completed = stopped.measured();
    require(completed && std::ranges::max(PanTiltModel::axisDistances(*completed, inside)) == 0.0, "finishing observation was lost");
    require(stopped.feed(outside, at) && stopped.feed(target, at) && stopped.settled()
            && completed && std::ranges::max(PanTiltModel::axisDistances(*completed, inside)) == 0.0,
            "completed attempt was reopened or its measured pose was overwritten");

    std::this_thread::sleep_for(hold + std::chrono::milliseconds(100));
    require(!retry.settled() && !reentered.settled() && !longer.settled(), "missing reports advanced hold intervals");
    // 回报墙钟倒退不影响单调钟驻留判定。
    require(retry.feed(target, at - std::chrono::seconds(10)) && reentered.feed(target, at) && longer.feed(target, at),
            "fresh intervals did not complete after their own hold and finishing reports");
    qInfo("PASS: fresh retry, reentry reset, stopped reports, hold bounds and completed observation freeze");
}
