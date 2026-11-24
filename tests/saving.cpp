#include "DAQFamily/AcqSaver.h"
#include "DAQFamily/DAQFrames.h"
#include "DAQFamily/JsonDocument.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <thread>
#include <chrono>
#include <cmath>
#include <concepts>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <memory>
#include <filesystem>
#include <future>
#include <sstream>
#include <system_error>
#include <type_traits>
#include <optional>
#include <utility>
#include <vector>
#include <string>
#include <span>
#include <QChar>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QIODevice>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <QTemporaryDir>
#include <QThread>

namespace {
int checks = 0;
void check(bool ok, const char *message)
{
    ++checks;
    if (!ok) { std::cerr << message << '\n'; std::exit(1); }
}

struct UnrelatedWriter { void write(AcqJson::Writer &) const {} };
static_assert(std::is_abstract_v<AcqJson::JsonValue>);
static_assert(!std::derived_from<AcqJson::JsonMember, AcqJson::JsonValue>);
static_assert(std::same_as<decltype(AcqJson::JsonMember::value), std::unique_ptr<AcqJson::JsonValue>>);
static_assert(!std::is_copy_constructible_v<AcqJson::JsonMember>);
static_assert(!std::is_constructible_v<AcqJson::JsonMember, std::string, std::unique_ptr<UnrelatedWriter>>);
static_assert(std::derived_from<AcqJson::JsonDocument<1>, AcqJson::JsonObject<1>>);
static_assert(!std::is_copy_constructible_v<AcqJson::JsonDocument<1>> && !std::is_move_constructible_v<AcqJson::JsonDocument<1>>);

void checkJsonNodes()
{
    using namespace AcqJson;
    QTemporaryDir temp;
    check(temp.isValid(), "temporary directory unavailable");
    const auto serialize = [&](const JsonValue &root) {
        ExclusiveFile file(QDir(temp.path()).filesystemPath() / "node");
        std::array<char, 256> buffer;
        rapidjson::FileWriteStream stream(file.get(), buffer.data(), buffer.size());
        Writer out(stream);
        root.write(out);
        stream.Flush();
        check(std::fseek(file.get(), 0, SEEK_SET) == 0, "cannot rewind node output");
        std::string text;
        while (const auto size = std::fread(buffer.data(), 1, buffer.size(), file.get()))
            text.append(buffer.data(), size);
        check(!std::ferror(file.get()), "cannot read node output");
        return text;
    };
    check(serialize(JsonInteger{9007199254740993LL}) == "9007199254740993",
          "integer root lost precision");
    auto source = std::make_unique<JsonString>("original");
    const auto *address = source.get();
    auto member = std::make_shared<JsonMember>("name", std::move(source));
    check(!source && member->value.get() == address, "member did not take ownership of the original node");
    const std::weak_ptr<JsonMember> retained = member;
    {
        const JsonObject<1> second{{member}};
        {
            const JsonObject<3> first{{member, nullptr, std::make_shared<JsonMember>("missing", nullptr)}};
            member.reset();
            check(serialize(first) == R"({"name":"original","missing":null})", "absent member or null field differs");
        }
        check(!retained.expired() && serialize(second) == R"({"name":"original"})", "second object lost its shared member");
    }
    check(retained.expired(), "last object did not release its member");
    std::weak_ptr<JsonString> observed;
    {
        auto text = std::make_shared<JsonString>("draft");
        observed = text;
        auto numbers = std::make_unique<JsonArray<2>>(std::array<std::shared_ptr<JsonValue>, 2>{
            std::make_shared<JsonInteger>(3), std::make_shared<JsonInteger>(2)});
        auto nested = std::make_unique<JsonObject<1>>(std::array{std::make_shared<JsonMember>("n", std::make_unique<JsonInteger>(9))});
        auto object = std::make_shared<JsonObject<2>>(std::array{
            std::make_shared<JsonMember>(std::string("a\0b", 3), std::move(numbers)),
            std::make_shared<JsonMember>("owned", std::move(nested))
        });
        const JsonArray<7> array{{
            std::move(object), std::make_shared<JsonBool>(false),
            text, std::make_shared<JsonNull>(), nullptr, std::make_shared<JsonObject<0>>(),
            std::make_shared<JsonArray<0>>()
        }};
        text->value = "wind";
        text.reset();
        check(!observed.expired(), "JSON array did not retain its shared element");
        check(serialize(array) == R"([{"a\u0000b":[3,2],"owned":{"n":9}},false,"wind",null,null,{},[]])",
              "heterogeneous JSON array order, nulls, nesting or shared value differs");
    }
    check(observed.expired(), "JSON array did not release its shared element");
}

// 只等待测试自己提交的单个文件成为完整 JSON，不给生产保存器增加排空/回调接口。
QJsonObject readCompleted(const QString &path)
{
    QElapsedTimer elapsed;
    elapsed.start();
    while (elapsed.elapsed() < 5000) {
        QFile file(path);
        if (QFileInfo(path).size() > 0 && file.open(QIODevice::ReadOnly)) {
            const auto document = QJsonDocument::fromJson(file.readAll());
            check(document.isObject(), "published acquisition file contains incomplete JSON");
            return document.object();
        }
        QThread::msleep(5);
    }
    check(false, "saved JSON did not complete");
    return {};
}

// 等写诊断的保存线程退出后再恢复 cerr，捕获缓冲覆盖整次异步写入。
std::string captureSaveError(const auto &submit)
{
    struct Buffer final : std::stringbuf {
        std::promise<std::string> message;
        int sync() override
        {
            message.set_value_at_thread_exit(str());
            return 0;
        }
    } buffer;
    auto result = buffer.message.get_future();
    auto *previous = std::cerr.rdbuf(&buffer);
    submit();
    const auto status = result.wait_for(std::chrono::seconds(5));
    std::cerr.rdbuf(previous);
    check(status == std::future_status::ready, "save failure diagnostic did not arrive");
    return result.get();
}

// 两路：A 正常换算；B 以 NaN 参考造出缺测风速，检查缺测写成 null。
using SavedARange = LinearMapping<0.0, 15.0, 2>;
using SavedAFrequency = LinearMapping<0.0, 1.0, 4>;
using SavedAWind = LinearMapping<-1.1625, 0.775, 4>;
using SavedASpectrum = Grid2D<SavedARange, SavedAFrequency, SavedAWind>;

template<MappingLike Range, MappingLike Frequency, MappingLike Wind>
struct SavedChannel
{
    using RangeType = Range;
    const char *name;
    std::shared_ptr<const Grid2D<Range, Frequency, Wind>> spectrum;
    std::shared_ptr<const Grid2D<Range, Frequency, Wind>> denoised;
    [[nodiscard]] const std::shared_ptr<const Grid2D<Range, Frequency, Wind>> &displaySpectrum() const noexcept { return spectrum; }
    std::shared_ptr<const Array1D<Range>> radialWind;
    std::shared_ptr<const Array1D<Range>> cnr;
};

template<MappingLike Range, MappingLike Frequency, MappingLike Wind>
[[nodiscard]] SavedChannel<Range, Frequency, Wind> makeSavedChannel(std::unique_ptr<Grid2D<Range, Frequency, Wind>> values, const char *name)
{
    auto radial = RadialWindCalculation::Calc(*values);
    return {name, std::move(values), nullptr, std::move(radial.ws), std::move(radial.cnr)};
}

using SavedAChannel = SavedChannel<SavedARange, SavedAFrequency, SavedAWind>;
constexpr double savedBSecondGate = 15.123456789012345;
constexpr std::array<double, 3> savedBEdges() { return {0.0, savedBSecondGate, 75.0}; }
using SavedBRange = NonLinearMapping<savedBEdges>;
// B 路要造缺测风速：频率轴照常，只把「下标 → 风速」映射换成恒 NaN。
struct MissingWind : LinearMapping<-1.1625, 0.775, 4>
{
    [[nodiscard]] static double at(std::size_t) noexcept { return std::numeric_limits<double>::quiet_NaN(); }
    [[nodiscard]] static double interpolate(double) noexcept { return std::numeric_limits<double>::quiet_NaN(); }
};
using SavedBSpectrum = Grid2D<SavedBRange, SavedAFrequency, MissingWind>;
using SavedBChannel = SavedChannel<SavedBRange, SavedAFrequency, MissingWind>;
// 轴的有效性由映射类型自己校验；这里直接验证表检查本身。
static_assert(MappingDetail::monotonic(std::array{0.0, 15.0, 75.0}));
static_assert(MappingDetail::monotonic(std::array{75.0, 15.0, 0.0}));
static_assert(MappingDetail::monotonic(std::array{0.0, 15.0, 15.0}));
static_assert(!MappingDetail::monotonic(std::array{0.0, 15.0, 10.0}));
using ProfileRange = LinearMapping<10.0, 10.0, 4>;
class SavedFrame final : public DAQCollector
{
public:
    using Frame = std::tuple<SavedAChannel, SavedBChannel>;
    [[nodiscard]] const Frame &channels() const noexcept { return *frame_; }
    [[nodiscard]] bool settled() const override { return frame_.has_value(); }
    explicit SavedFrame(const DAQParameters &p) : DAQCollector(p) {}
    std::vector<std::vector<unsigned char>> buildStart() const override { return {}; }
    int timeoutMs() const override { return 0; }
private:
    std::optional<Frame> frame_;
    void onFeed(const Feed &item, const RxTime at) override { frame_ = assemble(item, at); }
    std::optional<Frame> assemble(std::span<const unsigned char>, RxTime at)
    {
        frameTime_ = at;
        const std::array<double, 8> values{1, 2, 9, 2, 1, 3, 8, 3};
        auto a = std::make_unique<SavedASpectrum>();
        auto b = std::make_unique<SavedBSpectrum>();
        std::copy(values.begin(), values.end(), a->begin());
        std::copy(values.begin(), values.end(), b->begin());
        return Frame{makeSavedChannel(std::move(a), "A"), makeSavedChannel(std::move(b), "B")};
    }
};
static_assert(DAQCollectorLike<SavedFrame>);

using SingleBinRange = LinearMapping<0.0, 15.0, 10>;
using SingleBinFrequency = LinearMapping<0.0, 1.0, 1>;
using SingleBinWind = LinearMapping<-1.1625, 0.775, 1>;
using SingleBinSpectrum = Grid2D<SingleBinRange, SingleBinFrequency, SingleBinWind>;
using SingleBinChannel = SavedChannel<SingleBinRange, SingleBinFrequency, SingleBinWind>;
class SingleBinFrame final : public DAQCollector
{
public:
    using Frame = std::tuple<SingleBinChannel>;
    [[nodiscard]] const Frame &channels() const noexcept { return *frame_; }
    [[nodiscard]] bool settled() const override { return frame_.has_value(); }
    explicit SingleBinFrame(const DAQParameters &p) : DAQCollector(p) {}
    std::vector<std::vector<unsigned char>> buildStart() const override { return {}; }
    int timeoutMs() const override { return 0; }
private:
    std::optional<Frame> frame_;
    void onFeed(const Feed &item, const RxTime at) override { frame_ = assemble(item, at); }
    std::optional<Frame> assemble(std::span<const unsigned char>, RxTime at)
    {
        frameTime_ = at;
        auto values = std::make_unique<SingleBinSpectrum>();
        using Limits = std::numeric_limits<double>;
        const std::array samples{123456.5, 4.0, -39.2029, 999999.75, -0.0,
            Limits::denorm_min(), Limits::max(), Limits::infinity(), -Limits::infinity(), Limits::quiet_NaN()};
        std::ranges::copy(samples, values->begin());
        return Frame{makeSavedChannel(std::move(values), "A")};
    }
};

template<class T>
concept SaveFrameAccepted = requires(std::shared_ptr<T> frame) {
    AcqSaver::saveFrame(std::move(frame), std::string{});
};
static_assert(SaveFrameAccepted<const SavedFrame>);
static_assert(!SaveFrameAccepted<SavedFrame>);

// 存盘测试不经设备：自行派生通行证造参数（通行证只防误用，不防刻意派生）。
struct TestKey : DAQParamsKey { TestKey() {} };
static constexpr unsigned char payload[] = {'x'};
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    checkJsonNodes();
    QTemporaryDir temp;
    check(temp.isValid(), "temporary directory unavailable");
    const QDir root(QDir(temp.path()).filePath(QStringLiteral("采集根 +#%")));
    const auto saveRoot = root.filesystemPath();
    // 同一会话跨过本地午夜：目录取开始时间，两种帧时间文本取采集时间。
    using namespace std::chrono;
    const auto midnight = current_zone()->to_sys(local_days{year{2026}/November/21});
    const auto sessionTime = midnight - milliseconds{1};
    const RxTime at = midnight + milliseconds{7} + microseconds{999};
    const auto stem = QString::fromStdString(AcqSaver::fileStem(at));
    const QString sessionName = QStringLiteral("20261120_235959_采集 会话+%");
    const auto session = AcqSaver::sessionDir(sessionTime, "采集 会话+%");
    check(session == sessionName.toStdString(), "session did not retain its local date and UTF-8 tag");
    check(stem == "20261121_000000_007" && AcqSaver::timeStem(at) == "2026-11-21 00:00:00.007",
          "frame did not retain its own local date and truncated milliseconds");
    check(AcqSaver::fileStem(sessionTime) == "20261120_235959_999"
          && AcqSaver::timeStem(midnight) == "2026-11-21 00:00:00.000", "midnight boundary differs");

    // 无朝向帧：朝向写 null，未标定通道的风速写 null，CNR 照常。
    auto collecting = std::make_shared<SavedFrame>(DAQParameters(TestKey(), 3, std::nullopt, saveRoot, session, false));
    check(collecting->feed(payload, at), "frame did not complete");
    const std::shared_ptr<const SavedFrame> frame = std::move(collecting);
    AcqSaver::saveFrame(frame, "Card");
    const auto framePath = root.filePath(sessionName + "/" + stem + ".json");
    const auto saved = readCompleted(framePath);
    const auto info = saved.value("frame").toObject();
    check(info.value("session").toString() == sessionName && info.value("frameTime").toString().toStdString() == AcqSaver::timeStem(at)
          && info.value("azimuthDeg").isNull() && info.value("elevationDeg").isNull()
          && !info.value("sync").toBool() && info.value("accumSec").toInt() == 3 && info.value("card").toString() == "Card",
          "frame information differs");
    const auto channels = saved.value("channels").toArray();
    check(channels.size() == 2, "channel count differs");
    const auto a = channels[0].toObject(), b = channels[1].toObject();
    check(a.value("name").toString() == "A" && b.value("name").toString() == "B", "channel order or names differ");
    check(a.value("startRange").toDouble() == 0 && a.value("rangeStep").toDouble() == 15
          && a.value("startFreq").toDouble() == 0 && a.value("freqStep").toDouble() == 1
          && a.value("startWind").toDouble() == -1.1625 && a.value("windStep").toDouble() == 0.775,
          "channel axes differ");
    const auto spectrum = a.value("spectrum").toArray();
    check(spectrum.size() == 2 && spectrum[0].toArray().size() == 4 && spectrum[1].toArray()[2].toDouble() == 8,
          "spectrum rows differ");
    check(a.value("radialWind").toArray().size() == 2 && !a.value("radialWind").toArray()[0].isNull(), "wind missing");
    check(b.value("radialWind").toArray()[0].isNull() && !b.value("cnr").toArray()[0].isNull(), "missing wind not null");
    check(!a.contains("ranges") && !b.contains("startRange") && !b.contains("rangeStep")
              && b.value("ranges").toArray() == QJsonArray{0, savedBSecondGate}
              && b.value("spectrum").toArray().size() == 2,
          "uniform and non-uniform range axes did not retain their own JSON layout");

    auto mixedSource = std::make_shared<SavedFrame>(DAQParameters(TestKey(), 1, std::nullopt, saveRoot, "mixed-profile", true));
    check(mixedSource->feed(payload, at), "mixed profile source did not complete");
    auto mixedResult = std::make_shared<WindProfileFrame<SavedBRange>>(at, 0.5);
    (*mixedResult)[1] = LinAlg::Vec3(1, 0, 2);
    AcqSaver::saveWindProfiles(std::shared_ptr<const SavedFrame>(std::move(mixedSource)),
        std::tuple{std::shared_ptr<const WindProfileFrame<SavedBRange>>{},
                   std::shared_ptr<const WindProfileFrame<SavedBRange>>(std::move(mixedResult))});
    const auto mixed = readCompleted(root.filePath("mixed-profile/profile_" + stem + ".json"))
        .value("channels").toArray()[0].toObject();
    const auto mixedHeights = mixed.value("heights").toArray();
    check(!mixed.contains("heightStep") && mixedHeights.size() == 2 && mixedHeights[0].toDouble(-1) == 0
              && mixedHeights[1].toDouble() == savedBSecondGate * 0.5
              && mixed.value("verticalSpeed").toArray()[0].isNull()
              && mixed.value("verticalSpeed").toArray()[1].toDouble() == 2,
          "non-uniform profile height and missing gate were not saved");

    // 频点不足仍保存原谱；旧格式中无法拟合的两个产物保持空数组。
    auto single = std::make_shared<SingleBinFrame>(DAQParameters(TestKey(), 1, std::nullopt, saveRoot, "single", false));
    check(single->feed(payload, at), "single-bin frame did not complete");
    const auto singlePath = root.filePath("single/" + stem + ".json");
    check(root.mkpath("single"), "cannot prepare existing target");
    QFile previous(singlePath);
    check(previous.open(QIODevice::WriteOnly), "cannot seed existing target");
    previous.close();
    AcqSaver::saveFrame(std::shared_ptr<const SingleBinFrame>(std::move(single)), "Card");
    const auto singleSaved = readCompleted(singlePath)
        .value("channels").toArray()[0].toObject();
    check(singleSaved.value("spectrum").toArray()[0].toArray()[0].toDouble() == 123456
        && singleSaved.value("spectrum").toArray()[1].toArray()[0].toDouble() == 4
        && singleSaved.value("radialWind").isArray() && singleSaved.value("radialWind").toArray().isEmpty()
        && singleSaved.value("cnr").isArray() && singleSaved.value("cnr").toArray().isEmpty(), "single-bin save format differs");
    const auto singleRows = singleSaved.value("spectrum").toArray();
    const QJsonArray expectedSamples{123456, 4, -39.2029, 1e6, 0, std::numeric_limits<double>::denorm_min(),
        1.79769e308, QJsonValue::Null, QJsonValue::Null, QJsonValue::Null};
    check(singleRows.size() == expectedSamples.size(), "wrong sample count");
    for (qsizetype i = 0; i < singleRows.size(); ++i)
        check(singleRows[i].toArray() == QJsonArray{expectedSamples[i]}, "fixed-width sample did not round-trip");
    QFile singleBytes(singlePath);
    check(singleBytes.open(QIODevice::ReadOnly), "cannot inspect raw sample widths");
    check(singleBytes.readAll().contains("\"spectrum\":[[ 123456E+000],[ 400000E-005],[-392029E-004],"
        "[ 100000E+001],[           0],[ 494066E-329],[ 179769E+303],[        null],[        null],[        null]]"),
        "sample width, rounding, exponent or alignment differs");

    // 风廓线：东风 5 m/s、上升 0.5 m/s → 来向 90°。
    auto filling = std::make_shared<WindProfileFrame<ProfileRange>>(at, 1.0);
    (*filling)[0] = LinAlg::Vec3(-5, 0, 0.5);
    (*filling)[1] = LinAlg::Vec3(0, -3, 0);
    (*filling)[3] = LinAlg::Vec3::Zeros();
    const std::shared_ptr<const WindProfileFrame<ProfileRange>> frozen = std::move(filling);
    const auto unit = frozen;
    AcqSaver::saveWindProfiles(frame, std::tuple{std::shared_ptr<const WindProfileFrame<ProfileRange>>{}, unit});
    const auto profile = readCompleted(root.filePath(sessionName + "/profile_" + stem + ".json"));
    const auto first = profile.value("channels").toArray()[0].toObject();
    check(profile.value("frame").toObject().value("session").toString() == sessionName
          && first.value("name").toString() == "B" && first.value("startHeight").toDouble() == 10
          && first.value("heightStep").toDouble() == 10 && first.value("horizontalSpeed").toArray().size() == 4, "profile layout differs");
    check(std::abs(first.value("horizontalDirectionDeg").toArray()[0].toDouble() - 90.0) < 1e-3
          && std::abs(first.value("horizontalSpeed").toArray()[0].toDouble() - 5.0) < 1e-3
          && std::abs(first.value("verticalSpeed").toArray()[0].toDouble() - 0.5) < 1e-3
          && std::abs(first.value("horizontalDirectionDeg").toArray()[1].toDouble() - 0.0) < 1e-3,
          "profile direction or speeds differ");

    for (const auto *key : {"horizontalDirectionDeg", "horizontalSpeed", "verticalSpeed"})
        check(first.value(key).toArray()[2].isNull(), "missing layer must remain JSON null");
    check(first.value("horizontalSpeed").toArray()[3].toDouble(-1) == 0
          && first.value("verticalSpeed").toArray()[3].toDouble(-1) == 0, "calm layer must remain zero");

    // 原 Collector 的最后份额应在调用线程释放；保存线程只持上下文、同步时间和结果。
    // 用销毁线程身份验证，避免以写盘速度推断生命周期。
    const auto caller = std::this_thread::get_id();
    std::atomic<bool> destroyedHere = false;
    std::shared_ptr<SavedFrame> source(new SavedFrame(DAQParameters(TestKey(), 7,
        WorldModel(12, 30, 0), saveRoot, "released", true)),
        [caller, &destroyedHere](SavedFrame *value) {
            destroyedHere.store(std::this_thread::get_id() == caller);
            delete value;
        });
    check(source->feed(payload, at), "lifetime frame did not complete");
    std::shared_ptr<const SavedFrame> sourceFrame = std::move(source);
    const std::weak_ptr<const SavedFrame> sourceWeak = sourceFrame;
    auto result = std::make_shared<WindProfileFrame<ProfileRange>>(at + std::chrono::seconds(10), 1.0);
    (*result)[0] = LinAlg::Vec3(-5, 0, 0.5);
    (*result)[1] = LinAlg::Vec3(0, -3, 0);
    (*result)[3] = LinAlg::Vec3::Zeros();
    std::shared_ptr<const WindProfileFrame<ProfileRange>> onlyResult = std::move(result);
    AcqSaver::saveWindProfiles(std::move(sourceFrame), std::tuple{decltype(onlyResult){}, std::move(onlyResult)});
    check(sourceWeak.expired() && destroyedHere.load(), "profile saver retained Collector or destroyed it off-thread");
    const auto independent = readCompleted(root.filePath("released/profile_" + stem + ".json"));
    const auto independentInfo = independent.value("frame").toObject();
    check(independentInfo.size() == 6 && independentInfo.value("session").toString() == "released"
          && independentInfo.value("frameTime").toString().toStdString() == AcqSaver::timeStem(at)
          && independentInfo.value("azimuthDeg").toDouble() == 12
          && independentInfo.value("elevationDeg").toDouble() == 30
          && independentInfo.value("sync").toBool() && independentInfo.value("accumSec").toInt() == 7,
          "profile saver lost acquisition context or used result time instead of synchronization time");
    check(independent.value("channels") == profile.value("channels"), "direct profile traversal changed saved values");
    QFile exact(root.filePath("released/profile_" + stem + ".json"));
    check(exact.open(QIODevice::ReadOnly), "cannot read exact saved profile");
    check(exact.readAll().endsWith("\"horizontalDirectionDeg\":[ 900000E-004,           0,        null, 180000E-003],"
          "\"horizontalSpeed\":[ 500000E-005, 300000E-005,        null,           0],"
          "\"verticalSpeed\":[ 500000E-006,           0,        null,           0]}]}"),
          "profile JSON field order, numeric format or missing/calm values changed");

    // 整帧保存也只捕获结果份额；Collector 在调用线程释放后，原数组仍可写出。
    std::atomic<bool> frameDestroyedHere = false;
    std::shared_ptr<SavedFrame> savingSource(new SavedFrame(DAQParameters(TestKey(), 3,
        std::nullopt, saveRoot, "released-frame", false)),
        [caller, &frameDestroyedHere](SavedFrame *value) {
            frameDestroyedHere.store(std::this_thread::get_id() == caller);
            delete value;
        });
    check(savingSource->feed(payload, at), "independent save frame did not complete");
    std::shared_ptr<const SavedFrame> savingFrame = std::move(savingSource);
    const std::weak_ptr<const SavedFrame> savingWeak = savingFrame;
    AcqSaver::saveFrame(std::move(savingFrame), "Card");
    check(savingWeak.expired() && frameDestroyedHere.load(), "frame saver retained Collector or destroyed it off-thread");
    const auto savedIndependent = readCompleted(root.filePath("released-frame/" + stem + ".json"));
    auto expectedInfo = info;
    expectedInfo.insert("session", "released-frame");
    check(savedIndependent.value("frame").toObject() == expectedInfo
          && savedIndependent.value("channels") == saved.value("channels"),
          "frame saver lost context, channel order or original result values");
    QFile originalFile(framePath);
    QFile independentFile(root.filePath("released-frame/" + stem + ".json"));
    check(originalFile.open(QIODevice::ReadOnly) && independentFile.open(QIODevice::ReadOnly), "cannot compare saved frame bytes");
    const auto sessionField = "\"session\":\"" + sessionName.toStdString() + '"';
    auto originalBytes = originalFile.readAll().toStdString();
    check(originalBytes.find("\"radialWind\":[        null,        null]") != std::string::npos,
          "missing radial wind samples are not aligned JSON nulls");
    const auto sessionOffset = originalBytes.find(sessionField);
    check(sessionOffset != std::string::npos, "original frame lacks its UTF-8 session field");
    originalBytes.replace(sessionOffset, sessionField.size(), "\"session\":\"released-frame\"");
    check(originalBytes == independentFile.readAll().toStdString(),
          "frame JSON field order, numeric format or missing values changed");

    // 不落盘：saveRoot 为空时入口直接返回。
    AcqSaver::saveFrame(std::make_shared<const SavedFrame>(DAQParameters(TestKey(), 1, std::nullopt, std::nullopt, {}, false)),
                        "Card");

    // 字符串字段往返保留全部 JSON 控制字符、引号、反斜杠和 UTF-8；不改变普通帧格式。
    QString cardName = QString::fromUtf8("采集卡 \"A\" \\");
    for (ushort code = 0; code < 0x20; ++code) cardName.append(QChar(code));
    auto escapedFrame = std::make_shared<SavedFrame>(DAQParameters(TestKey(), 1, std::nullopt, saveRoot, "escaped", false));
    check(escapedFrame->feed(payload, at), "escape frame did not complete");
    AcqSaver::saveFrame(std::shared_ptr<const SavedFrame>(std::move(escapedFrame)), cardName.toStdString());
    const QString escapedPath = root.filePath("escaped/" + stem + ".json");
    check(readCompleted(escapedPath).value("frame").toObject().value("card").toString() == cardName,
          "JSON string controls, quotes, backslashes or UTF-8 did not round-trip");
    QFile escapedFile(escapedPath);
    check(escapedFile.open(QIODevice::ReadOnly), "cannot inspect escaped JSON");
    const auto escapedBytes = escapedFile.readAll();
    for (char code = 0; code < 0x20; ++code)
        check(!escapedBytes.contains(code), "raw control character leaked into JSON");

    // 用普通文件阻挡目录创建，用目录占据目标文件名；跨平台稳定触发两种失败，不依赖权限配置。
    QFile obstacle(root.filePath("obstacle"));
    check(obstacle.open(QIODevice::WriteOnly), "cannot create directory obstacle");
    obstacle.close();
    auto blockedFrame = std::make_shared<SavedFrame>(DAQParameters(TestKey(), 1, std::nullopt, saveRoot, "obstacle/session", false));
    check(blockedFrame->feed(payload, at), "blocked frame did not complete");
    std::error_code directoryError;
    std::filesystem::create_directories(saveRoot / "obstacle/session", directoryError);
    check(bool(directoryError), "expected directory creation failure");
    const auto directoryFailure = captureSaveError([&] {
        AcqSaver::saveFrame(std::shared_ptr<const SavedFrame>(std::move(blockedFrame)), "Card");
    });
    const auto directory = root.filePath("obstacle/session").toStdString();
    check(directoryFailure == "Cannot create acquisition directory: " + directory + " for file: "
          + directory + "/" + stem.toStdString() + ".json (" + directoryError.message() + ")\n",
          "directory failure lacks stage, path or concrete error");

    const auto occupiedPath = root.filePath("occupied/profile_" + stem + ".json");
    check(QDir().mkpath(occupiedPath), "cannot create filename obstacle");
    auto occupiedFrame = std::make_shared<SavedFrame>(DAQParameters(TestKey(), 1, std::nullopt, saveRoot, "occupied", true));
    check(occupiedFrame->feed(payload, at), "occupied frame did not complete");
    const auto fileFailure = captureSaveError([&] {
        AcqSaver::saveWindProfiles(std::shared_ptr<const SavedFrame>(std::move(occupiedFrame)), std::tuple{unit});
    });
    check(fileFailure == "Cannot open acquisition file: " + occupiedPath.toStdString() + " ("
          + std::make_error_code(std::errc::is_a_directory).message() + ")\n",
          "file failure lacks stage, path or concrete error");
#ifdef _WIN32
    // 已发布文件仍由读写者独占时，验证生产保存路径报告发布失败并撤除这次暂存。
    const auto busyDir = saveRoot / "busy";
    std::filesystem::create_directory(busyDir);
    const auto busyPath = busyDir / (stem.toStdString() + ".json");
    auto busyFrame = std::make_shared<SavedFrame>(DAQParameters(TestKey(), 1, std::nullopt, saveRoot, "busy", false));
    check(busyFrame->feed(payload, at), "busy frame did not complete");
    {
        ExclusiveFile holder(busyPath);
        check(std::fputs("{}", holder.get()) >= 0 && std::fflush(holder.get()) == 0, "cannot prepare previous file");
        const auto message = captureSaveError([&] {
            AcqSaver::saveFrame(std::shared_ptr<const SavedFrame>(busyFrame), "Card");
        });
        const auto bytes = busyPath.generic_u8string();
        check(message.starts_with("Cannot save acquisition file: " + std::string(bytes.begin(), bytes.end()) + " ("),
              "busy target did not report publication failure");
    }
    QFile busyFile(busyPath);
    check(busyFile.open(QIODevice::ReadOnly) && busyFile.readAll() == "{}", "failed publication lost previous JSON");
    busyFile.close();
    for (const auto &entry : std::filesystem::directory_iterator(busyDir))
        check(entry.path() == busyPath, "failed publication left temporary files");
    AcqSaver::saveFrame(std::shared_ptr<const SavedFrame>(std::move(busyFrame)), "Card");
    // 先等原先的空对象被替换，再验证重试发布的帧。
    QElapsedTimer wait;
    wait.start();
    while (QFileInfo(busyPath).size() <= 2 && wait.elapsed() < 5000) QThread::msleep(5);
    check(readCompleted(busyFile.fileName()).value("frame").toObject().value("card").toString() == "Card",
          "unlocked acquisition was not published on retry");
#endif
    std::cout << "saving checks passed: " << checks << '\n';
    return 0;
}
