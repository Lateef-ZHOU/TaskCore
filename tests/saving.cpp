#include "DAQFamily/AcqSaver.h"
#include "DAQFamily/DAQFrames.h"
#include "DAQFamily/JsonDocument.h"
#include "ObjectPolicy.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <concepts>
#include <cstddef>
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
#include <QByteArray>
#include <QChar>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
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

struct UnrelatedWriter { bool write(AcqJson::Writer &) const { return true; } };
static_assert(!std::derived_from<AcqJson::JsonMember, AcqJson::JsonValue>);
static_assert(std::same_as<decltype(AcqJson::JsonMember::value), std::shared_ptr<const AcqJson::JsonValue>>);
static_assert(!std::is_constructible_v<AcqJson::JsonMember, std::string, std::shared_ptr<const UnrelatedWriter>>);
static_assert(std::derived_from<AcqJson::JsonDocument<1>, AcqJson::JsonObject<1>>);

std::string serialize(const AcqJson::JsonValue &root)
{
    std::ostringstream text;
    rapidjson::OStreamWrapper stream(text);
    AcqJson::Writer out(stream);
    check(root.write(out), "JSON node serialization failed");
    return text.str();
}

void checkJsonNodes()
{
    using namespace AcqJson;
    constexpr double fraction = 1.2345678901234567;
    check(serialize(JsonDouble<6>{fraction}) == "1.23457" && serialize(JsonDouble<17>{fraction}) == "1.2345678901234567",
          "double root did not use the requested precision");
    check(serialize(JsonDouble<6>{-0.0}) == "0" && serialize(JsonDouble<17>{std::numeric_limits<double>::infinity()}) == "null"
          && serialize(JsonDouble<6>{std::numeric_limits<double>::quiet_NaN()}) == "null",
          "double root did not normalize signed zero or nonfinite values");
    check(serialize(JsonInteger{9007199254740993LL}) == "9007199254740993",
          "integer root lost precision");
    const JsonMember member{"name", std::make_shared<const JsonString>("original")};
    JsonMember copy = member;
    check(copy.value == member.value, "copy did not share the original JSON node");
    const JsonMember replacement{"count", std::make_shared<const JsonInteger>(7)};
    copy = replacement;
    check(copy.value == replacement.value, "assigned member did not share the replacement node");
    const JsonObject<4> fields{{member, std::move(copy), JsonMember{"omitted", nullptr},
                                JsonMember{"missing", std::make_shared<const JsonNull>()}}};
    check(serialize(fields) == R"({"name":"original","count":7,"missing":null})",
          "member assignment, omitted value or explicit null changed the serialized fields");
    check(serialize(JsonObject<1>{{JsonMember{"omitted", nullptr}}}) == "{}", "empty field emitted a key");
    std::weak_ptr<JsonString> observed;
    {
        auto text = std::make_shared<JsonString>("draft");
        observed = text;
        auto numbers = std::make_shared<const JsonArray<2>>(std::array<std::shared_ptr<JsonValue>, 2>{
            std::make_shared<JsonInteger>(3), std::make_shared<JsonInteger>(2)});
        auto nested = std::make_shared<const JsonObject<1>>(std::array{JsonMember{"n", std::make_shared<const JsonInteger>(9)}});
        auto object = std::make_shared<JsonObject<2>>(std::array{
            JsonMember{std::string("a\0b", 3), std::move(numbers)},
            JsonMember{"owned", std::move(nested)}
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
        if (file.open(QIODevice::ReadOnly)) {
            const auto document = QJsonDocument::fromJson(file.readAll());
            if (document.isObject()) return document.object();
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
using SavedASpectrum = PowerSpectrum<SavedARange, SavedAFrequency, SavedAWind>;

template<MappingLike Range, MappingLike Frequency, MappingLike Wind>
[[nodiscard]] AcqSaver::WindChannel<Range, Frequency, Wind> makeSavedChannel(std::unique_ptr<PowerSpectrum<Range, Frequency, Wind>> values, const char *name)
{
    auto radial = RadialWindCalculation::Calc(*values);
    return {name, std::move(values), std::move(radial.ws), std::move(radial.cnr)};
}

using SavedAChannel = AcqSaver::WindChannel<SavedARange, SavedAFrequency, SavedAWind>;
constexpr double savedBSecondGate = 15.123456789012345;
struct SavedBEdges final
{
    static constexpr std::size_t size = 2;
    [[nodiscard]] static consteval std::array<double, size> makeCoordinates() noexcept
    { return {0.0, savedBSecondGate}; }
};
using SavedBRange = MonotonicTableMapping<SavedBEdges>;
static_assert(ValueObject<SavedBEdges>);
// B 路要造缺测风速：频率轴照常，只把「下标 → 风速」映射换成恒 NaN。
struct MissingWind : SavedAWind
{
    [[nodiscard]] double at(std::size_t) const noexcept override
    { return std::numeric_limits<double>::quiet_NaN(); }
};
using SavedBSpectrum = PowerSpectrum<SavedBRange, SavedAFrequency, MissingWind>;
using SavedBChannel = AcqSaver::WindChannel<SavedBRange, SavedAFrequency, MissingWind>;

struct IndependentAxis final : Mapping<3>
{
    [[nodiscard]] constexpr double at(std::size_t index) const noexcept override
    {
        const double i = static_cast<double>(index);
        return 4.0 + 2.0 * i * i;
    }
};
static_assert(ValueObject<IndependentAxis>);
static_assert(MappingLike<IndependentAxis> && !LinearMappingLike<IndependentAxis>);

struct ProfileRange : LinearMapping<10.0, 10.0, 4>
{
    inline static thread_local int reads = 0;
    [[nodiscard]] double at(std::size_t gate) const noexcept override
    {
        ++reads;
        return LinearMapping::at(gate);
    }
};
class SavedFrame final : public DAQCollector
{
public:
    using Frame = std::tuple<SavedAChannel, SavedBChannel>;
    [[nodiscard]] const Frame &channels() const noexcept { return *frame_; }
    [[nodiscard]] bool settled() const override { return frame_.has_value(); }
    explicit SavedFrame(const AcqSaver::Context &p) : DAQCollector(p.runtime), accumSec(p.accumSec) {}
    const int accumSec;
    [[nodiscard]] std::shared_ptr<SavedFrame> makeSelf() const
    {
        return std::make_shared<SavedFrame>(AcqSaver::Context{accumSec, runtime});
    }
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
using SingleBinSpectrum = PowerSpectrum<SingleBinRange, SingleBinFrequency, SingleBinWind>;
using SingleBinChannel = AcqSaver::WindChannel<SingleBinRange, SingleBinFrequency, SingleBinWind>;
class SingleBinFrame final : public DAQCollector
{
public:
    using Frame = std::tuple<SingleBinChannel>;
    [[nodiscard]] const Frame &channels() const noexcept { return *frame_; }
    [[nodiscard]] bool settled() const override { return frame_.has_value(); }
    explicit SingleBinFrame(const AcqSaver::Context &p) : DAQCollector(p.runtime), accumSec(p.accumSec) {}
    const int accumSec;
    [[nodiscard]] std::shared_ptr<SingleBinFrame> makeSelf() const
    {
        return std::make_shared<SingleBinFrame>(AcqSaver::Context{accumSec, runtime});
    }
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
concept WindInput = requires(T data, RxTime at, const AcqSaver::Context &context) {
    AcqSaver::saveWind(std::move(data), at, "Card", context);
};
template<class T>
concept ProfileInput = requires(T data, RxTime at, const AcqSaver::Context &context) {
    AcqSaver::saveProfile(std::move(data), at, "Card", context);
};
using WindInputPair = std::array<SavedAChannel, 2>;
using ProfileInputPair = std::array<AcqSaver::ProfileChannel<ProfileRange>, 2>;
static_assert(!WindInput<WindInputPair> && !ProfileInput<WindInputPair>);
static_assert(!ProfileInput<ProfileInputPair> && !WindInput<ProfileInputPair>);
template<class... T>
concept WindChannels = requires(const T &...ch, RxTime at, const AcqSaver::Context &context) {
    AcqSaver::saveWind(at, "Card", context, ch...);
};
template<class... T>
concept ProfileChannels = requires(const T &...ch, RxTime at, const AcqSaver::Context &context) {
    AcqSaver::saveProfile(at, "Card", context, ch...);
};
struct DisplayChannel : SavedAChannel { std::unique_ptr<int> displayOnly; };
using ProfileA = AcqSaver::ProfileChannel<SavedARange>;
using ProfileB = AcqSaver::ProfileChannel<SavedBRange>;
static_assert(WindChannels<DisplayChannel, SavedBChannel> && ProfileChannels<ProfileA, ProfileB>);
static_assert(!WindChannels<SavedAChannel, ProfileB> && !ProfileChannels<ProfileA, SavedBChannel>);

static_assert(std::same_as<decltype(std::declval<const SavedAChannel &>().makeJsonObject()), AcqJson::JsonObject<10>>);
static_assert(std::same_as<decltype(std::declval<const SavedBChannel &>().makeJsonObject()), AcqJson::JsonObject<9>>);
static_assert(std::same_as<decltype(std::declval<const ProfileA &>().makeJsonObject()), AcqJson::JsonObject<6>>);
static_assert(std::same_as<decltype(std::declval<const ProfileB &>().makeJsonObject()), AcqJson::JsonObject<5>>);

void checkChannelObjects(RxTime at)
{
    auto spectrum = std::make_shared<SavedASpectrum>();
    auto radial = std::make_shared<Array1D<SavedARange>>();
    auto cnr = std::make_shared<Array1D<SavedARange>>();
    (*spectrum)[0] = 11;
    (*radial)[0] = -2;
    (*cnr)[0] = 3;
    const std::weak_ptr spectrumOwner = spectrum;
    const std::weak_ptr radialOwner = radial;
    const std::weak_ptr cnrOwner = cnr;
    {
        const auto object = SavedAChannel{"wind", std::move(spectrum), std::move(radial), std::move(cnr)}.makeJsonObject();
        check(!spectrumOwner.expired() && !radialOwner.expired() && !cnrOwner.expired(), "wind object lost its frames");
        const auto json = QJsonDocument::fromJson(QByteArray::fromStdString(serialize(object))).object();
        check(json.value("name").toString() == "wind" && json.value("spectrum").toArray().at(0).toArray().at(0).toDouble() == 11
              && json.value("radialWind").toArray().at(0).toDouble() == -2 && json.value("cnr").toArray().at(0).toDouble() == 3,
              "wind object changed after channel destruction");
    }
    check(spectrumOwner.expired() && radialOwner.expired() && cnrOwner.expired(), "wind object did not release its frames");

    auto profile = std::make_shared<WindProfileFrame<SavedBRange>>(at, 0.5);
    (*profile)[1] = LinAlg::ColumnVector<3>(-5, 0, 2);
    const std::weak_ptr profileOwner = profile;
    {
        const auto object = ProfileB{"profile", std::move(profile)}.makeJsonObject();
        check(!profileOwner.expired(), "profile object lost its frame");
        const auto json = QJsonDocument::fromJson(QByteArray::fromStdString(serialize(object))).object();
        check(json.value("name").toString() == "profile" && json.value("heights").toArray() == QJsonArray{0, savedBSecondGate * 0.5}
              && json.value("horizontalDirectionDeg").toArray() == QJsonArray{QJsonValue::Null, 90}
              && json.value("horizontalSpeed").toArray() == QJsonArray{QJsonValue::Null, 5}
              && json.value("verticalSpeed").toArray() == QJsonArray{QJsonValue::Null, 2}, "profile object changed after channel destruction");
    }
    check(profileOwner.expired(), "profile object did not release its frame");
}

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
    checkChannelObjects(at);
    const auto frameFile = QString::fromStdString(AcqSaver::fileName("wind", at));
    const auto profileFile = QString::fromStdString(AcqSaver::fileName("profile", at));
    const QString sessionName = QStringLiteral("Card_20261120_235959");
    const auto session = AcqSaver::sessionDir("Card", sessionTime);
    check(session == sessionName.toStdString() && AcqSaver::sessionDir("Card", at) == "Card_20261121_000000",
          "session directory did not follow its local start time");
    check(frameFile == "wind_20261121_000000_007.json" && profileFile == "profile_20261121_000000_007.json",
          "frame filenames did not retain their prefix, local date and truncated milliseconds");
    check(AcqSaver::fileName("wind", sessionTime) == "wind_20261120_235959_999.json"
              && AcqSaver::fileName("profile", midnight) == "profile_20261121_000000_000.json",
          "midnight filename boundary differs");

    // 无朝向帧：朝向写 null，未标定通道的风速写 null，CNR 照常。
    auto collecting = std::make_shared<SavedFrame>(AcqSaver::Context{3, {std::nullopt, saveRoot, session, false}});
    check(collecting->feed(payload, at), "frame did not complete");
    const std::shared_ptr<const SavedFrame> frame = std::move(collecting);
    std::apply([&](const auto &...ch) { AcqSaver::saveWind(at, "Card", {frame->accumSec, frame->runtime}, ch...); },
               frame->channels());
    const auto framePath = root.filePath(sessionName + "/" + frameFile);
    const auto saved = readCompleted(framePath);
    const auto info = saved.value("frame").toObject();
    check(info.value("session").toString() == sessionName && info.value("frameTime").toString() == "2026-11-21 00:00:00.007"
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

    // 独立轴只通过 at() 提供坐标，核对功率谱和风廓线的实际文件。
    const AcqSaver::Context independentContext{1, {std::nullopt, saveRoot, "independent-axis", true}};
    using IndependentSpectrum = PowerSpectrum<IndependentAxis, IndependentAxis, IndependentAxis>;
    const AcqSaver::WindChannel<IndependentAxis, IndependentAxis, IndependentAxis> independentChannel{
        "independent", std::make_shared<const IndependentSpectrum>(), {}, {}};
    AcqSaver::saveWind(at, "Card", independentContext, independentChannel);
    const auto independentWindChannels = readCompleted(root.filePath("independent-axis/" + frameFile))
        .value("channels").toArray();
    check(independentWindChannels.size() == 1, "independent wind channel was not saved");
    const auto independentWind = independentWindChannels[0].toObject();
    const QJsonArray independentCoordinates{4, 6, 12};
    check(independentWind.value("ranges").toArray() == independentCoordinates
          && independentWind.value("freqs").toArray() == independentCoordinates
          && independentWind.value("winds").toArray() == independentCoordinates,
          "independent wind axes did not use at() coordinates");
    for (const auto *key : {"startRange", "rangeStep", "startFreq", "freqStep", "startWind", "windStep"})
        check(!independentWind.contains(key), "independent wind axis wrote a linear field");

    const AcqSaver::ProfileChannel<IndependentAxis> independentProfile{
        "independent", std::make_shared<const WindProfileFrame<IndependentAxis>>(at, 0.5)};
    AcqSaver::saveProfile(at, "Card", independentContext, independentProfile);
    const auto independentProfiles = readCompleted(root.filePath("independent-axis/" + profileFile))
        .value("channels").toArray();
    check(independentProfiles.size() == 1, "independent profile channel was not saved");
    const auto independentProfileJson = independentProfiles[0].toObject();
    check(independentProfileJson.value("heights").toArray() == QJsonArray{2, 3, 6}
          && !independentProfileJson.contains("startHeight") && !independentProfileJson.contains("heightStep"),
          "independent profile did not save scaled at() coordinates");

    const AcqSaver::Context mixedContext{1, {std::nullopt, saveRoot, "mixed-profile", true}};
    auto mixedResult = std::make_shared<WindProfileFrame<SavedBRange>>(at, 0.5);
    (*mixedResult)[1] = LinAlg::ColumnVector<3>(1, 0, 2);
    const std::weak_ptr<const WindProfileFrame<SavedBRange>> mixedOwner = mixedResult;
    auto mixedChannels = std::tuple{
        AcqSaver::ProfileChannel<SavedARange>{"A", {}},
        AcqSaver::ProfileChannel<SavedBRange>{"mixed-profile-result", std::move(mixedResult)}};
    check(!mixedOwner.expired(), "non-uniform channel lost the profile before save");
    AcqSaver::saveProfile(at, "Card", mixedContext, std::get<0>(mixedChannels), std::get<1>(mixedChannels));
    const auto mixed = readCompleted(root.filePath("mixed-profile/" + profileFile))
        .value("channels").toArray()[0].toObject();
    const auto mixedHeights = mixed.value("heights").toArray();
    check(mixed.value("name").toString() == "mixed-profile-result" && !mixed.contains("heightStep") && mixedHeights.size() == 2 && mixedHeights[0].toDouble(-1) == 0
              && mixedHeights[1].toDouble() == savedBSecondGate * 0.5
              && mixed.value("verticalSpeed").toArray()[0].isNull()
              && mixed.value("verticalSpeed").toArray()[1].toDouble() == 2,
          "non-uniform profile height and missing gate were not saved");

    // 频点不足仍保存原谱；旧格式中无法拟合的两个产物保持空数组。
    auto single = std::make_shared<SingleBinFrame>(AcqSaver::Context{1, {std::nullopt, saveRoot, "single", false}});
    check(single->feed(payload, at), "single-bin frame did not complete");
    const auto singlePath = root.filePath("single/" + frameFile);
    check(root.mkpath("single"), "cannot prepare existing target");
    QFile previous(singlePath);
    check(previous.open(QIODevice::WriteOnly), "cannot seed existing target");
    previous.close();
    AcqSaver::saveWind(at, "Card", {single->accumSec, single->runtime}, std::get<0>(single->channels()));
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
    (*filling)[0] = LinAlg::ColumnVector<3>(-5, 0, 0.5);
    (*filling)[1] = LinAlg::ColumnVector<3>(0, -3, 0);
    (*filling)[3] = LinAlg::ColumnVector<3>{};
    const std::shared_ptr<const WindProfileFrame<ProfileRange>> frozen = std::move(filling);
    const auto unit = frozen;
    AcqSaver::saveProfile(at, "Card", {frame->accumSec, frame->runtime},
        AcqSaver::ProfileChannel<ProfileRange>{"A", {}}, AcqSaver::ProfileChannel<ProfileRange>{"B", unit});
    const auto profile = readCompleted(root.filePath(sessionName + "/" + profileFile));
    const auto first = profile.value("channels").toArray()[0].toObject();
    check(profile.value("frame").toObject().value("session").toString() == sessionName
          && profile.value("frame").toObject().value("card").toString() == "Card"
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

    // 两张卡共用会话和帧时刻，各自的目录内均须包含两种结果。
    const std::string secondCard = "设备 B";
    const AcqSaver::Context secondContext{3, {std::nullopt, saveRoot,
        AcqSaver::sessionDir(secondCard, sessionTime), true}};
    AcqSaver::saveWind(at, secondCard, secondContext, std::get<0>(frame->channels()));
    AcqSaver::saveProfile(at, secondCard, secondContext, AcqSaver::ProfileChannel<ProfileRange>{"B", unit});
    const QString secondDir = QStringLiteral("设备 B_20261120_235959/");
    for (const auto &file : {frameFile, profileFile}) {
        check(readCompleted(root.filePath(secondDir + file)).value("frame").toObject().value("card").toString()
                  == QString::fromStdString(secondCard), "second card missing from its session directory");
        check(readCompleted(root.filePath(sessionName + "/" + file)).value("frame").toObject().value("card").toString()
                  == "Card", "second card overwrote first card at the same frame time");
    }

    // 只用显式同步帧时间、设备名和保存参数即可写廓线，结果自身可带不同时刻。
    const AcqSaver::Context profileContext{7, {WorldModel(12, 30, 0), saveRoot, "released", true}};
    {
        auto result = std::make_shared<WindProfileFrame<ProfileRange>>(at + std::chrono::seconds(10), 1.0);
        (*result)[0] = LinAlg::ColumnVector<3>(-5, 0, 0.5);
        (*result)[1] = LinAlg::ColumnVector<3>(0, -3, 0);
        (*result)[3] = LinAlg::ColumnVector<3>{};
        const std::weak_ptr<const WindProfileFrame<ProfileRange>> owner = result;
        ProfileRange::reads = 0;
        const AcqSaver::ProfileChannel<ProfileRange> channel{"B", std::move(result)};
        check(!owner.expired(), "uniform channel lost the profile before save");
        AcqSaver::saveProfile(at, "设备 B", profileContext, channel);
        check(ProfileRange::reads == 0, "profile JSON was prepared on the caller thread");
    }
    const auto independent = readCompleted(root.filePath("released/" + profileFile));
    const auto independentInfo = independent.value("frame").toObject();
    check(independentInfo.size() == 7 && independentInfo.value("card").toString() == QStringLiteral("设备 B")
          && independentInfo.value("session").toString() == "released"
          && independentInfo.value("frameTime").toString() == "2026-11-21 00:00:00.007"
          && independentInfo.value("azimuthDeg").toDouble() == 12
          && independentInfo.value("elevationDeg").toDouble() == 30
          && independentInfo.value("sync").toBool() && independentInfo.value("accumSec").toInt() == 7,
          "profile saver lost acquisition context or used result time instead of synchronization time");
    check(independent.value("channels") == profile.value("channels"), "direct profile traversal changed saved values");
    QFile exact(root.filePath("released/" + profileFile));
    check(exact.open(QIODevice::ReadOnly), "cannot read exact saved profile");
    check(exact.readAll().endsWith("\"horizontalDirectionDeg\":[ 900000E-004,           0,        null, 180000E-003],"
          "\"horizontalSpeed\":[ 500000E-005, 300000E-005,        null,           0],"
          "\"verticalSpeed\":[ 500000E-006,           0,        null,           0]}]}"),
          "profile JSON field order, numeric format or missing/calm values changed");

    // 在调用 saveWind 前就释放 Collector，验证通道数据独立保活了原谱和两个一维结果。
    const AcqSaver::Context windContext{3, {std::nullopt, saveRoot, "released-frame", false}};
    {
        auto savingFrame = std::make_shared<SavedFrame>(windContext);
        check(savingFrame->feed(payload, at), "independent save frame did not complete");
        const std::weak_ptr<const SavedFrame> savingWeak = savingFrame;
        auto windChannels = savingFrame->channels();
        savingFrame.reset();
        check(savingWeak.expired(), "wind channels retained Collector");
        std::apply([&](const auto &...ch) { AcqSaver::saveWind(at, "Card", windContext, ch...); },
                   windChannels);
    }
    const auto savedIndependent = readCompleted(root.filePath("released-frame/" + frameFile));
    auto expectedInfo = info;
    expectedInfo.insert("session", "released-frame");
    check(savedIndependent.value("frame").toObject() == expectedInfo
          && savedIndependent.value("channels") == saved.value("channels"),
          "frame saver lost context, channel order or original result values");
    QFile originalFile(framePath);
    QFile independentFile(root.filePath("released-frame/" + frameFile));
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
    const AcqSaver::Context disabled{1, {std::nullopt, std::nullopt, {}, false}};
    ProfileRange::reads = 0;
    std::apply([&](const auto &...ch) { AcqSaver::saveWind(at, "Card", disabled, ch...); },
               frame->channels());
    AcqSaver::saveProfile(at, "Card", disabled, AcqSaver::ProfileChannel<ProfileRange>{"B", unit});
    check(ProfileRange::reads == 0, "disabled save prepared profile JSON");

    // 字符串字段往返保留全部 JSON 控制字符、引号、反斜杠和 UTF-8；不改变普通帧格式。
    QString cardName = QString::fromUtf8("采集卡 \"A\" \\");
    for (ushort code = 0; code < 0x20; ++code) cardName.append(QChar(code));
    auto escapedFrame = std::make_shared<SavedFrame>(AcqSaver::Context{1, {std::nullopt, saveRoot, "escaped", false}});
    check(escapedFrame->feed(payload, at), "escape frame did not complete");
    std::apply([&](const auto &...ch) { AcqSaver::saveWind(at, cardName.toStdString(), {escapedFrame->accumSec, escapedFrame->runtime}, ch...); },
               escapedFrame->channels());
    const QString escapedPath = root.filePath("escaped/" + frameFile);
    check(readCompleted(escapedPath).value("frame").toObject().value("card").toString() == cardName,
          "JSON string controls, quotes, backslashes or UTF-8 did not round-trip");
    QFile escapedFile(escapedPath);
    check(escapedFile.open(QIODevice::ReadOnly), "cannot inspect escaped JSON");
    const auto escapedBytes = escapedFile.readAll();
    for (char code = 0; code < 0x20; ++code)
        check(!escapedBytes.contains(code), "raw control character leaked into JSON");

    // 直接传入的通道缺少原谱时沿用写出失败日志。
    const AcqSaver::Context incomplete{1, {std::nullopt, saveRoot, "incomplete", false}};
    const auto incompleteFailure = captureSaveError([&] {
        AcqSaver::saveWind(at, "Card", incomplete, SavedAChannel{});
    });
    check(incompleteFailure == "Cannot save acquisition file: " + root.filePath("incomplete/" + frameFile).toStdString() + "\n",
          "missing source spectrum did not report a save failure");

    // 用普通文件阻挡目录创建，用目录占据目标文件名；跨平台稳定触发两种失败，不依赖权限配置。
    QFile obstacle(root.filePath("obstacle"));
    check(obstacle.open(QIODevice::WriteOnly), "cannot create directory obstacle");
    obstacle.close();
    auto blockedFrame = std::make_shared<SavedFrame>(AcqSaver::Context{1, {std::nullopt, saveRoot, "obstacle/session", false}});
    check(blockedFrame->feed(payload, at), "blocked frame did not complete");
    std::error_code directoryError;
    std::filesystem::create_directories(saveRoot / "obstacle/session", directoryError);
    check(bool(directoryError), "expected directory creation failure");
    const auto directoryFailure = captureSaveError([&] {
        std::apply([&](const auto &...ch) { AcqSaver::saveWind(at, "Card", {blockedFrame->accumSec, blockedFrame->runtime}, ch...); },
                   blockedFrame->channels());
    });
    const auto directory = root.filePath("obstacle/session").toStdString();
    check(directoryFailure == "Cannot create acquisition directory: " + directory + " for file: "
          + directory + "/" + frameFile.toStdString() + " (" + directoryError.message() + ")\n",
          "directory failure lacks stage, path or concrete error");

    const auto occupiedPath = root.filePath("occupied/" + profileFile);
    check(QDir().mkpath(occupiedPath), "cannot create filename obstacle");
    const AcqSaver::Context occupied{1, {std::nullopt, saveRoot, "occupied", true}};
    const auto fileFailure = captureSaveError([&] {
        AcqSaver::saveProfile(at, "Card", occupied, AcqSaver::ProfileChannel<ProfileRange>{"A", unit});
    });
    check(fileFailure == "Cannot save acquisition file: " + occupiedPath.toStdString() + "\n",
          "file save failure did not report the target path");
    std::cout << "saving checks passed: " << checks << '\n';
    return 0;
}
