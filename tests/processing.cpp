#include "ObjectPolicy.h"
#include <vector>
#include <array>
#include <string>
#include <atomic>
#include <cmath>
#include <numbers>
#include <functional>
#include <filesystem>
#include "DAQFamily/DAQDevice.h"
#include "DAQFamily/AcqSaver.h"
#include <boost/circular_buffer.hpp>
#include "DAQFamily/DAQFrames.h"
#include <QByteArray>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QSemaphore>

// 包含 NUL 和高位字节，检查接收链按长度借用原地址，不把二进制输入当字符串或另复制一份。
static constexpr unsigned char inputBytes[] = {'f', 0, 0xff, 'm', 'e'};

struct Transport
{
    QSemaphore input;
    std::atomic<bool> stopped{false};
};
struct Parameters
{
    std::shared_ptr<Transport> transport;
    bool operator==(const Parameters &) const = default;
};

class TestHandle : public Handle<Parameters, Transport>
{
    Q_OBJECT
public:
    using Handle::Handle;
    ~TestHandle() override = default;
Q_SIGNALS:
    void connectionChanged(HandleCore::ResourcePhase) override;
    void logMessage(const std::string &) const override;
private:
    std::shared_ptr<Transport> connOpen(const Parameters &p) override { return p.transport; }
    bool connLoop(std::shared_ptr<Transport> c,
        std::function<void(std::shared_ptr<Transport>, std::span<const unsigned char>, RxTime)> sink) override
    {
        for (;;) {
            c->input.acquire();
            if (c->stopped.load()) return true;
            sink(c, inputBytes, std::chrono::system_clock::now());
        }
    }
    void connBreak(std::shared_ptr<Transport> c) const override
    {
        if (c) { c->stopped.store(true); c->input.release(); }
    }
    bool connSend(std::shared_ptr<Transport> c, const std::vector<unsigned char> &view) const override
    {
        const auto bytes = QByteArray::fromRawData(reinterpret_cast<const char *>(view.data()), static_cast<qsizetype>(view.size()));
        if (bytes == "start") c->input.release();
        return true;
    }
    RXRuling onRX(std::span<const unsigned char> view, RxTime at, std::shared_ptr<Transport>) override
    {
        return {view, RXRuling::Decode, at}; }
    TXRuling onTX(const std::vector<unsigned char> &payload, std::shared_ptr<Transport>) const override
    {
        return {{payload.begin(), payload.end()}, TXRuling::Encode}; }
};

// 一路两门、八个频点：每次进料即一整帧，峰在 4 MHz，零风速参考 3.5 MHz → 径向风 0.5 m/s。
// 测试型号取 2 μm：λ/2 = 1 m/s/MHz，便于手算。
using TestRange = LinearMapping<100.0, 30.0, 2>;
using TestFrequency = LinearMapping<0.0, 1.0, 8>;
using TestWind = LinearMapping<-3.5, 1.0, 8>;
using TestSpectrum = PowerSpectrum<TestRange, TestFrequency, TestWind>;
using TestChannel = AcqSaver::WindChannel<TestRange, TestFrequency, TestWind>;

[[nodiscard]] TestChannel makeTestChannel(std::unique_ptr<TestSpectrum> values)
{
    auto radial = RadialWindCalculation::Calc(*values);
    return {"test", std::move(values), std::move(radial.ws), std::move(radial.cnr)};
}

class TestCollector final : public DAQCollector
{
public:
    using Frame = std::tuple<TestChannel>;
    [[nodiscard]] const Frame &channels() const noexcept { return *frame_; }
    [[nodiscard]] bool settled() const override { return frame_.has_value(); }
    TestCollector(const DAQParamsKey &, int seconds, Runtime timing = {})
        : DAQCollector(std::move(timing)), accumSec(seconds) {}
    const int accumSec;
    [[nodiscard]] std::shared_ptr<TestCollector> makeSelf() const
    {
        return std::make_shared<TestCollector>(static_cast<const DAQParamsKey &>(*this), accumSec, runtime);
    }

    std::vector<std::vector<unsigned char>> buildStart() const override { return {{'s', 't', 'a', 'r', 't'}}; }
    int timeoutMs() const override { return 0; }
    [[nodiscard]] QThread *processedOn() const noexcept { return processedOn_; }
private:
    std::optional<Frame> frame_;
    void onFeed(const Feed &item, const RxTime at) override { frame_ = assemble(item, at); }

    // 每口料即一整帧：在收包线程解析与处理。
    std::optional<Frame> assemble(std::span<const unsigned char> bytes, RxTime at)
    {
        if (bytes.data() != inputBytes || bytes.size() != sizeof(inputBytes) || bytes[1] != 0 || bytes[2] != 0xff)
            return std::nullopt;
        frameTime_ = at;
        processedOn_ = QThread::currentThread();
        auto values = std::make_unique<TestSpectrum>();
        for (std::size_t row = 0; row < TestRange::count; ++row)
            for (std::size_t column = 0; column < TestFrequency::count; ++column) {
                const double offset = static_cast<double>(column) - 4.0;
                (*values)[row * TestFrequency::count + column] = 1.0 + 100.0 * std::exp(-(offset * offset) / 2.0);
            }
        return Frame{makeTestChannel(std::move(values))};
    }
    QThread *processedOn_ = nullptr;
};

class TestDevice final : public DAQDevice<TestHandle, TestCollector>
{
    Q_OBJECT
public:
    using Channels = std::shared_ptr<const TestCollector::Frame>;
    using Profiles = std::tuple<AcqSaver::ProfileChannel<TestRange>>;
    TestDevice() : DAQDevice("test", {}, nullptr) {}
    ~TestDevice() override { PreDestruction(); }
    // 测试型号接受 1~10 秒。
    std::shared_ptr<DAQCollector> paramsFor(int accumSec) const override
    {
        if (accumSec < 1 || accumSec > 10) return {};
        return this->parametersForModel(accumSec);
    }
Q_SIGNALS:
    void lockChanged(HandleCore::ResourcePhase) override;
    void channelsReady(const Channels &channels);
    void profilesReady(const Profiles &profiles);
private:
    void onConsume(const std::shared_ptr<const TestCollector> &frame) override
    {
        Q_EMIT this->channelsReady(std::make_shared<const TestCollector::Frame>(frame->channels()));
        const auto card = this->objectName().toStdString();
        AcqSaver::saveWind(frame->frameTime(), card, {frame->accumSec, frame->runtime}, std::get<0>(frame->channels()));
        beams_.push_back(frame);
        if (!frame->runtime.sync || !beams_.full()) return;
        std::array<WindProfile::Input<TestRange>, WindProfile::kBeams> inputs;
        for (std::size_t beam = 0; beam < inputs.size(); ++beam)
            inputs[beam] = {beams_[beam]->runtime.pose, std::get<0>(beams_[beam]->channels()).radialWind};
        Profiles profiles{AcqSaver::ProfileChannel<TestRange>{std::get<0>(frame->channels()).name,
            WindProfile::Calc<TestRange>(inputs, frame->frameTime())}};
        Q_EMIT this->profilesReady(profiles);
        AcqSaver::saveProfile(frame->frameTime(), card, {frame->accumSec, frame->runtime}, std::get<0>(profiles));
    }

    boost::circular_buffer<std::shared_ptr<const TestCollector>> beams_{WindProfile::kBeams};

    void PreDestruction() noexcept final
    {
        static_assert(FinalLifecycleLayer<TestDevice, decltype(&TestDevice::PreDestruction),
                                          HandleBase, DeviceBase>);
        DAQDevice::PreDestruction();
    }
};
static_assert(RestrictedStationaryObject<DAQDevice<TestHandle, TestCollector>> && StationaryObject<TestDevice>);
static_assert(std::derived_from<TestDevice, FamilyDevice<TestHandle, TestCollector, DAQFamily>>);
template<class P> concept HasAccumulation = requires(P &p) { p.accumSec; };
template<class P> concept ChangesAccumulation = requires(P &p) { p.accumSec = 2; };
static_assert(!HasAccumulation<DAQCollector> && HasAccumulation<TestCollector>);
static_assert(!ChangesAccumulation<TestCollector>);
template<class D> concept StartsRaw = requires(D &d, std::shared_ptr<const TestCollector> s) { d.start(s, {}, {}); };
static_assert(!StartsRaw<TestDevice>);
static_assert(!std::derived_from<DAQFamily, QObject> && std::derived_from<TestDevice, TestHandle>);

template<class Predicate> bool until(Predicate predicate)
{
    QElapsedTimer timer;
    timer.start();
    while (!predicate() && timer.elapsed() < 3000) {
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
    return predicate();
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    TestDevice device;
    DAQFamily &family = device;
    if (&family.deviceView() != static_cast<DeviceBase *>(&device)
        || &family.deviceView().handleView() != static_cast<const HandleBase *>(&device))
        qFatal("DAQ family view must borrow the device and its transport");
    int spectra = 0, radials = 0, profiles = 0, completed = 0;
    std::weak_ptr<const TestSpectrum> notifiedSpectrum;
    QObject::connect(&device, &TestDevice::channelsReady, &app, [&](const TestDevice::Channels &channels) {
        const auto &channel = std::get<0>(*channels);
        if (channel.spectrum->size() != 16 || QThread::currentThread() != app.thread()) qFatal("spectrum signal differs");
        if (channel.radialWind->size() != 2 || TestRange::start != 100 || TestRange::step != 30
            || channel.cnr->size() != 2 || std::abs((*channel.radialWind)[0] - 0.5) > 0.05)
            qFatal("standard radial processing differs");
        notifiedSpectrum = channel.spectrum;
        ++spectra;
        ++radials;
    });
    QObject::connect(&device, &TestDevice::profilesReady, &app, [&](const TestDevice::Profiles &result) {
        const auto &profile = std::get<0>(result).profile;
        // 第 0 束 100 m 起、30 m 门距，60° 仰角：高度起点 100·sin60°、层距 30·sin60°。
        if (!profile || profile->size() != 2 || std::abs(profile->start() - 100 * std::sin(std::numbers::pi / 3)) > 1e-9
            || std::abs(profile->step() - 30 * std::sin(std::numbers::pi / 3)) > 1e-9) qFatal("wind profile differs");
        ++profiles;
    });
    if (!device.open(Parameters{std::make_shared<Transport>()}) || !until([&] { return device.isOpen(); })) return 1;
    // 四个方位各一帧，第四帧带同步位：前三帧不反演，第四帧对满环反演一次。
    TestDevice issuer;
    const auto parameters = issuer.paramsFor(1);
    if (!parameters) return 6;
    struct OtherModel final : DAQCollector {
        OtherModel() : DAQCollector(Runtime{}) {}
        bool settled() const override { return false; }
        std::vector<std::vector<unsigned char>> buildStart() const override { return {}; }
        int timeoutMs() const override { return 0; }
        void onFeed(const Feed &, RxTime) override {}
    };
    if (family.begin(std::make_shared<const OtherModel>(), {}, {})) return 7;
    for (int i = 0; i < 4; ++i) {
        parameters->runtime = {WorldModel(i * 90.0, 60.0), std::nullopt, "s", i == 3};
        if (!family.begin(parameters, [&](auto frame) {
            const auto typed = std::dynamic_pointer_cast<const TestCollector>(frame);
            if (!typed || !typed->settled() || typed->processedOn() == app.thread() || QThread::currentThread() != app.thread())
                qFatal("frame was not processed on the receive thread before completion");
            if (std::get<0>(typed->channels()).spectrum != notifiedSpectrum.lock()) qFatal("signal copied the spectrum");
            if (typed->runtime.sessionDir != "s" || typed->runtime.sync != (i == 3))
                qFatal("submitted frame followed subsequent draft changes");
            ++completed;
        }, {})) return 2;
        parameters->runtime = {};
        if (!until([&] { return completed == i + 1 && radials == i + 1; })) return 2;
        if (profiles != (i == 3 ? 1 : 0)) return 3;
    }
    // 越出型号范围的参数在 paramsFor 处拦下，造不出参数，也就到不了 begin。
    if (device.paramsFor(11)) return 5;
    if (spectra != 4) return 4;
    device.startTest(11, false, {}, "rejected");
    if (device.holder()) return 6;
    // 有效参数进入单卡协程后跨多轮复用；停止仍沿原取消链释放本卡的锁。
    device.startTest(1, false, {}, "single-card");
    if (!device.holder() || !until([&] { return spectra >= 6; })) return 7;
    device.cancelTest();
    if (device.holder() || profiles != 1) return 8;
    // 首单已经发出时切换目录。外部接收者取走每单的快照，桌面保存入口不再写同一帧。
    device.setSaveDirectory("first");
    device.setSaving(true);
    int forwarded = 0;
    device.startTest(1, false, {}, "external", [&](const TestCollector &frame, const auto &directory) {
        if (frame.runtime.saveRoot || frame.runtime.sessionDir != "external" || !frame.settled()
            || std::get<0>(frame.channels()).spectrum != notifiedSpectrum.lock())
            qFatal("external sink did not receive the original completed frame");
        if ((forwarded == 0 && directory != std::filesystem::path("first"))
            || (forwarded == 1 && directory != std::filesystem::path("second"))
            || (forwarded >= 2 && directory))
            qFatal("external sink received the wrong save directory");
        if (++forwarded == 2) device.setSaving(false);
    });
    device.setSaveDirectory("second");
    if (!until([&] { return forwarded >= 3; })) return 9;
    device.cancelTest();
    if (device.holder() || profiles != 1 || device.saving()) return 10;
    return 0;
}
#include "processing.moc"
