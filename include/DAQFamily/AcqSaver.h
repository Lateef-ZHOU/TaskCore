#pragma once
#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <syncstream>
#include <format>
#include <system_error>
#include <concepts>
#include <cstddef>
#include <cmath>
#include <memory>
#include <limits>
#include <numbers>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <ranges>

#include "DAQFamily/JsonDocument.h"
#include "DAQFamily/DAQCollector.h"
#include "DataArrays.h"
#include "DAQFamily/DAQFrames.h"
#include "RunBase.h" // RxTime

template <typename C>
concept SavableDAQCollector = DAQCollectorLike<C> && requires(const C &collector) {
    { collector.channels() } -> std::same_as<const typename C::Frame &>;
};

// ============================================================
// AcqSaver 根据采集上下文和通道结果确定文件名、字段及数值格式，交给 JsonDocument 保存。
//
//   · 每帧一个 JSON：<root>/<会话>/<帧时间>.json，功率谱、径向风与 CNR 合并；
//   · 风廓线同构：  <root>/<会话>/profile_<同步帧时间>.json。
//   键名英文；常规数值 6 位有效数字，逐点坐标 17 位；缺测（NaN / 无朝向）写 null。两种文件按各自通道顺序写出名称和结果。
//
// 入口起 detached 线程即返回，线程按值持只读份额；逐段流式写出，不在内存里整体构造 JSON。
// 保存入口统一检查 saveRoot，空时不启动写盘线程。进程退出不等待保存线程，目标文件可能只写入一部分。
// ============================================================
class AcqSaver
{
public:
    template<MappingLike Range, MappingLike Frequency, MappingLike Wind>
    struct WindChannel
    {
        using RangeType = Range;
        std::string name;
        std::shared_ptr<const Grid2D<Range, Frequency, Wind>> spectrum;
        std::shared_ptr<const Array1D<Range>> radialWind;
        std::shared_ptr<const Array1D<Range>> cnr;
    };

    template<MappingLike Range>
    struct ProfileChannel
    {
        std::string name;
        std::shared_ptr<const WindProfileFrame<Range>> profile;
    };

    // sessionDir 只吃 run 级参数（一轮采集共用一个目录），由编排层算好经 Collector 上下文递下；
    // 帧级文件名由帧时刻现算。
    [[nodiscard]] static std::string sessionDir(const RxTime sessionTime, const std::string &tag)
    {
        const auto time = std::chrono::floor<std::chrono::seconds>(calendarTime(sessionTime));
        return std::format("{:%Y%m%d_%H%M%S}_{}", time, tag);
    }
    [[nodiscard]] static std::string fileStem(const RxTime frameTime)
    {
        const auto time = calendarTime(frameTime);
        const auto seconds = std::chrono::floor<std::chrono::seconds>(time);
        return std::format("{:%Y%m%d_%H%M%S}_{:03}", seconds, (time - seconds).count());
    }
    [[nodiscard]] static std::string timeStem(const RxTime frameTime)
    {
        return std::format("{:%F %T}", calendarTime(frameTime));
    }

    // 完成帧以只读份额交入；线程只持上下文、帧时刻、设备标识与结果份额，不延长 Collector 寿命。
    template <SavableDAQCollector C>
    static void saveFrame(std::shared_ptr<const C> frame, std::string card)
    {
        if (!frame || !frame->parameters.saveRoot) return;
        // 只复制保存所需的名称与份额，绘图用的去本底谱随官邸结果释放。
        auto channels = std::apply([](const auto &...ch) {
            return std::tuple{WindChannel(ch)...};
        }, frame->channels());
        std::thread([context = frame->parameters, at = frame->frameTime(),
                     channels = std::move(channels), card = std::move(card)] {
            std::apply([&](const auto &...ch) {
                writeDocument(context, at, &card, AcqJson::JsonArray<sizeof...(ch)>{{channelObject(ch)...}});
            }, channels);
        }).detach();
    }

    // 同步点的一组风廓线落盘；线程只保留上下文、同步帧时刻和结果份额，不延长 Collector 寿命。
    template <DAQCollectorLike C, MappingLike... Ranges>
    static void saveWindProfiles(std::shared_ptr<const C> frame,
        std::tuple<ProfileChannel<Ranges>...> channels)
    {
        if (!frame || !frame->parameters.saveRoot
            || !std::apply([](const auto &...ch) { return (bool(ch.profile) || ...); }, channels)) return;
        std::thread([context = frame->parameters, at = frame->frameTime(), channels = std::move(channels)] {
            writeDocument(context, at, nullptr, StreamedArray{[&](const auto &element) {
                const auto addProfile = [&](const auto &channel) {
                    return !channel.profile || element(profileObject(channel));
                };
                return std::apply([&](const auto &...ch) { return (addProfile(ch) && ...); }, channels);
            }});
        }).detach();
    }

private:
    [[nodiscard]] static std::chrono::local_time<std::chrono::milliseconds> calendarTime(const RxTime at)
    {
        return std::chrono::current_zone()->to_local(std::chrono::time_point_cast<std::chrono::milliseconds>(at));
    }

    template<int Precision>
    struct Decimal : AcqJson::JsonValue
    {
        explicit Decimal(double number) : value(number) {}
        double value;
        [[nodiscard]] bool write(AcqJson::Writer &out) const override
        {
            if (!std::isfinite(value)) return out.Null();
            std::array<char, 32> buffer;
            const auto result = std::to_chars(buffer.data(), buffer.data() + buffer.size(),
                value == 0.0 ? 0.0 : value, std::chars_format::general, Precision);
            return result.ec == std::errc{}
                && out.RawValue(buffer.data(), static_cast<std::size_t>(result.ptr - buffer.data()), rapidjson::kNumberType);
        }
    };
    using Number = Decimal<6>;
    using Coordinate = Decimal<std::numeric_limits<double>::max_digits10>;

    // 保存线程直接遍历大数组和实际存在的风廓线通道。
    template<class Elements>
    struct StreamedArray : AcqJson::JsonValue
    {
        explicit StreamedArray(Elements enumerate) : elements(std::move(enumerate)) {}
        Elements elements;
        [[nodiscard]] bool write(AcqJson::Writer &out) const override
        {
            return out.StartArray()
                && elements([&](const AcqJson::JsonValue &element) { return element.write(out); })
                && out.EndArray();
        }
    };

    // 一个测量值占 12 字节，零和缺测在同一宽度内右对齐。
    struct Sample : public AcqJson::JsonValue
    {
        explicit Sample(double measurement) : value(measurement) {}
        double value;
        [[nodiscard]] bool write(AcqJson::Writer &out) const override
        {
            if (!std::isfinite(value)) {
                constexpr char missing[] = "        null";
                return out.RawValue(missing, sizeof(missing) - 1, rapidjson::kNullType);
            }
            if (value == 0.0) {
                constexpr char zero[] = "           0";
                return out.RawValue(zero, sizeof(zero) - 1, rapidjson::kNumberType);
            }

            // 先按六位有效数字舍入成 d.ddddde±NN，再在文本上移位，保留次正规数。
            std::array<char, 16> scientific;
            const auto result = std::to_chars(scientific.data(), scientific.data() + scientific.size(),
                std::abs(value), std::chars_format::scientific, 5);
            if (result.ec != std::errc{}) return false;
            const char *sign = scientific.data() + 8;
            int exponent = 0;
            const auto parsed = std::from_chars(*sign == '+' ? sign + 1 : sign, result.ptr, exponent);
            if (parsed.ec != std::errc{} || parsed.ptr != result.ptr) return false;
            exponent -= 5;

            char field[] = " 000000E+000";
            field[0] = value < 0 ? '-' : ' ';
            field[1] = scientific[0];
            std::copy_n(scientific.data() + 2, 5, field + 2);
            field[8] = exponent < 0 ? '-' : '+';
            const int magnitude = std::abs(exponent); // binary64 移位后的指数为 -329 到 +303。
            field[9]  = static_cast<char>('0' + magnitude / 100);
            field[10] = static_cast<char>('0' + magnitude / 10 % 10);
            field[11] = static_cast<char>('0' + magnitude % 10);
            return out.RawValue(field, sizeof(field) - 1, rapidjson::kNumberType);
        }
    };

    template<class Leaf, std::ranges::viewable_range R>
    static auto numberArray(R &&values)
    {
        return StreamedArray{[values = std::views::all(std::forward<R>(values))](const auto &element) {
            for (const double value : values)
                if (!element(Leaf{value})) return false;
            return true;
        }};
    }

    template<std::size_t N, class Leaf>
    class JsonNumber final : public AcqJson::JsonValue
    {
    public:
        explicit JsonNumber(std::shared_ptr<const std::array<double, N>> values) noexcept
            : values_(std::move(values)) {}
        [[nodiscard]] bool write(AcqJson::Writer &out) const override
        {
            if (!out.StartArray()) return false;
            if (values_) {
                for (const double value : *values_)
                    if (!Leaf{value}.write(out)) return false;
            }
            return out.EndArray();
        }
    private:
        std::shared_ptr<const std::array<double, N>> values_;
    };

    template<std::derived_from<AcqJson::JsonValue> Value>
    static AcqJson::JsonMember field(std::string key, Value value)
    {
        return {std::move(key), std::make_unique<Value>(std::move(value))};
    }

    static std::string utf8Path(const std::filesystem::path &path)
    {
        const auto text = path.generic_u8string();
        return {text.begin(), text.end()};
    }

    // 两种文件共用帧元信息和通道数组。后台线程持有的数据覆盖整次同步遍历。
    template<std::derived_from<AcqJson::JsonValue> Channels>
    static void writeDocument(const DAQParameters &context, const RxTime at, const std::string *card,
        Channels channels)
    {
        using namespace AcqJson;
        const std::u8string session(context.sessionDir.begin(), context.sessionDir.end());
        const auto filename = (card ? "" : "profile_") + fileStem(at) + ".json";
        auto metadata = JsonObject<7>{{
            field("session", JsonString{context.sessionDir}),
            field("frameTime", JsonString{timeStem(at)}),
            context.pose ? field("azimuthDeg", Number{context.pose->azimuth()}) : field("azimuthDeg", JsonNull{}),
            context.pose ? field("elevationDeg", Number{context.pose->elevation()}) : field("elevationDeg", JsonNull{}),
            field("sync", JsonBool{context.sync}),
            field("accumSec", Number{static_cast<double>(context.accumSec)}),
            JsonMember{"card", card ? std::make_unique<JsonString>(*card) : nullptr}
        }};
        const auto directory = *context.saveRoot / session;
        const auto target = directory / filename;
        std::error_code ec;
        if (!directory.empty()) std::filesystem::create_directories(directory, ec);
        if (ec) {
            std::osyncstream(std::cerr) << "Cannot create acquisition directory: " << utf8Path(directory)
                << " for file: " << utf8Path(target) << " (" << ec.message() << ')' << std::endl;
            return;
        }
        const JsonDocument<2> document{{
            field("frame", std::move(metadata)), field("channels", std::move(channels))
        }};
        if (!document.save(target))
            std::osyncstream(std::cerr) << "Cannot save acquisition file: " << utf8Path(target) << std::endl;
    }

    template<MappingLike Axis>
    static std::array<AcqJson::JsonMember, 2> axisFields(
        const char *startKey, const char *stepKey, const char *pointsKey)
    {
        if constexpr (Axis::uniform) {
            return {field(startKey, Number{Axis::start}), field(stepKey, Number{Axis::step})};
        } else {
            const auto indices = std::views::iota(std::size_t{0}, static_cast<std::size_t>(Axis::count));
            auto points = indices | std::views::transform([](std::size_t i) { return Axis::at(i); });
            return {field(pointsKey, numberArray<Coordinate>(std::move(points)))};
        }
    }

    template<MappingLike Range, MappingLike Frequency, MappingLike Wind>
    static std::shared_ptr<AcqJson::JsonValue> channelObject(const WindChannel<Range, Frequency, Wind> &channel)
    {
        using namespace AcqJson;
        auto range = axisFields<Range>("startRange", "rangeStep", "ranges");
        auto frequency = axisFields<Frequency>("startFreq", "freqStep", "freqs");
        auto wind = axisFields<Wind>("startWind", "windStep", "winds");
        return std::make_shared<JsonObject<10>>(std::array{
            field("name", JsonString{channel.name}),
            std::move(range[0]), std::move(range[1]), std::move(frequency[0]), std::move(frequency[1]),
            std::move(wind[0]), std::move(wind[1]),
            field("spectrum", StreamedArray{[spectrum = channel.spectrum](const auto &row) {
                for (int gate = 0; gate < Range::count; ++gate)
                    if (!row(numberArray<Sample>(spectrum->row(gate)))) return false;
                return true;
            }}),
            field("radialWind", JsonNumber<Range::count, Sample>{Array1D<Range>::shareValues(channel.radialWind)}),
            field("cnr", JsonNumber<Range::count, Number>{Array1D<Range>::shareValues(channel.cnr)})
        });
    }

    template<MappingLike Range>
    static auto profileObject(const ProfileChannel<Range> &channel)
    {
        using namespace AcqJson;
        const auto &profile = *channel.profile;
        auto [height, step] = [&profile]() -> std::array<JsonMember, 2> {
            if constexpr (Range::uniform) {
                return {field("startHeight", Number{profile.start()}), field("heightStep", Number{profile.step()})};
            } else {
                const auto indices = std::views::iota(std::size_t{0}, static_cast<std::size_t>(Range::count));
                auto heights = indices | std::views::transform([&profile](std::size_t gate) { return profile.position(gate); });
                return {field("heights", numberArray<Coordinate>(std::move(heights)))};
            }
        }();
        const auto winds = profile.values();
        return JsonObject<6>{{
            field("name", JsonString{channel.name}), std::move(height), std::move(step),
            field("horizontalDirectionDeg", numberArray<Sample>(winds | std::views::transform([](const auto &wind) {
                if (!wind) return std::numeric_limits<double>::quiet_NaN();
                double from = std::atan2(-wind->x(), -wind->y()) * 180.0 / std::numbers::pi;
                if (from < 0.0) from += 360.0;
                if (from >= 360.0) from -= 360.0;
                return from;
            }))),
            field("horizontalSpeed", numberArray<Sample>(winds | std::views::transform([](const auto &wind) {
                return wind ? std::hypot(wind->x(), wind->y()) : std::numeric_limits<double>::quiet_NaN();
            }))),
            field("verticalSpeed", numberArray<Sample>(winds | std::views::transform([](const auto &wind) {
                return wind ? wind->z() : std::numeric_limits<double>::quiet_NaN();
            })))
        }};
    }
};
