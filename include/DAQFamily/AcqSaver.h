#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <format>
#include <system_error>
#include <concepts>
#include <cstddef>
#include <cmath>
#include <memory>
#include <limits>
#include <numbers>
#include <optional>
#include <string>
#include <syncstream>
#include <thread>
#include <tuple>
#include <type_traits>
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
// AcqSaver —— 采集卡族唯一的落盘格式与路径政策。写出只由本类负责：入参是具体收集器（通道元组与上下文）
// 和风廓线结果，官邸不参与；以后改写法只改这里。
//
//   · 每帧一个 JSON：<root>/<会话>/<帧时间>.json，功率谱、径向风与 CNR 合并；
//   · 风廓线同构：  <root>/<会话>/profile_<同步帧时间>.json。
//   键名英文；常规数值 6 位有效数字，逐点坐标 17 位；缺测（NaN / 无朝向）写 null；通道顺序与名称取自采集帧。
//
// 入口起 detached 线程即返回，线程按值持只读份额；逐段流式写出，不在内存里整体构造 JSON。
// 保存入口统一检查 saveRoot，空时不启动写盘线程。进程退出不等待保存线程，发布前退出可能留下暂存目录。
// ============================================================
class AcqSaver
{
public:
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
        std::thread([context = frame->parameters, at = frame->frameTime(),
                     channels = frame->channels(), card = std::move(card)] {
            std::apply([&](const auto &...ch) {
                writeDocument(context, at, &card, AcqJson::JsonArray<sizeof...(ch)>{{channelObject(ch)...}});
            }, channels);
        }).detach();
    }

    // 同步点的一组风廓线落盘；线程只保留上下文、同步帧时刻和结果份额，不延长 Collector 寿命。
    template <SavableDAQCollector C, class... Ranges>
    static void saveWindProfiles(std::shared_ptr<const C> frame,
        std::tuple<std::shared_ptr<const TimedArray1D<Ranges, std::optional<LinAlg::Vec3>>>...> channels)
    {
        if (!frame || !frame->parameters.saveRoot
            || !std::apply([](const auto &...p) { return (bool(p) || ...); }, channels)) return;
        auto names = std::apply([](const auto &...ch) {
            return std::array<std::string, sizeof...(ch)>{(ch.name ? ch.name : "")...};
        }, frame->channels());
        std::thread([context = frame->parameters, at = frame->frameTime(), channels = std::move(channels), names = std::move(names)] {
            writeDocument(context, at, nullptr, StreamedArray{[&](const auto &element) {
                std::size_t index = 0;
                const auto addProfile = [&](const auto &profile) {
                    if (profile) element(profileObject(*profile, index < names.size() ? names[index] : ""));
                    ++index;
                };
                std::apply([&](const auto &...profile) { (addProfile(profile), ...); }, channels);
            }});
        }).detach();
    }

private:
    [[nodiscard]] static std::chrono::local_time<std::chrono::milliseconds> calendarTime(const RxTime at)
    {
        return std::chrono::current_zone()->to_local(std::chrono::time_point_cast<std::chrono::milliseconds>(at));
    }

    // 同目录暂存，成功关闭后发布；中途失败由析构清理。
    class StagedFile
    {
    public:
        explicit StagedFile(std::filesystem::path path) : path_(std::move(path)) {}
        ~StagedFile()
        {
            if (staging_.empty()) return;
            if (file_.is_open()) file_.close();
            std::error_code ignored;
            std::filesystem::remove(staging_ / "frame", ignored);
            std::filesystem::remove(staging_, ignored);
        }
        [[nodiscard]] bool open()
        {
            const auto dir = path_.parent_path();
            std::error_code ec;
            if (!dir.empty()) std::filesystem::create_directories(dir, ec);
            if (ec) {
                std::osyncstream(std::cerr) << "Cannot create acquisition directory: " << utf8Path(dir)
                    << " for file: " << utf8Path(path_) << " (" << ec.message() << ')' << std::endl;
                return false;
            }
            if (std::filesystem::is_directory(path_, ec))
                return fail("open", std::make_error_code(std::errc::is_a_directory));

            // C++20 通过原子创建同卷目录独占暂存空间，并发写同一目标也各有自己的文件。
            static std::atomic<unsigned long long> serial{0};
            for (;;) {
                auto candidate = dir / (".acq-save-" + std::to_string(serial.fetch_add(1, std::memory_order_relaxed)));
                if (std::filesystem::create_directory(candidate, ec)) {
                    staging_ = std::move(candidate);
                    break;
                }
                if (ec && ec != std::errc::file_exists) return fail("open", ec);
            }
            file_.open(staging_ / "frame", std::ios::binary);
            if (!file_.is_open()) return fail("open", {errno, std::generic_category()});
            return true;
        }
        std::ofstream &stream() noexcept { return file_; }
        void commit()
        {
            file_.close();
            if (!file_) {
                fail("save", std::make_error_code(std::io_errc::stream));
                return;
            }
            std::error_code ec;
            std::filesystem::rename(staging_ / "frame", path_, ec);
            if (ec) fail("save", ec);
        }
        bool fail(const char *stage, const std::error_code &ec) const
        {
            std::osyncstream(std::cerr) << "Cannot " << stage << " acquisition file: " << utf8Path(path_)
                << " (" << ec.message() << ')' << std::endl;
            return false;
        }
    private:
        static std::string utf8Path(const std::filesystem::path &path)
        {
            const auto bytes = path.generic_u8string();
            return {bytes.begin(), bytes.end()};
        }
        std::filesystem::path path_, staging_;
        std::ofstream file_;
    };

    template<int Precision>
    struct Decimal : AcqJson::JsonValue
    {
        explicit Decimal(double number) : value(number) {}
        double value;
        void write(AcqJson::Writer &out) const override
        {
            if (!std::isfinite(value)) {
                out.Null();
                return;
            }
            std::array<char, 32> buffer;
            const auto result = std::to_chars(buffer.data(), buffer.data() + buffer.size(),
                value == 0.0 ? 0.0 : value, std::chars_format::general, Precision);
            if (result.ec != std::errc{}) throw std::system_error(std::make_error_code(result.ec));
            out.RawValue(buffer.data(), static_cast<std::size_t>(result.ptr - buffer.data()), rapidjson::kNumberType);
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
        void write(AcqJson::Writer &out) const override
        {
            out.StartArray();
            elements([&](const AcqJson::JsonValue &element) { element.write(out); });
            out.EndArray();
        }
    };

    // 一个测量值占 12 字节，零和缺测在同一宽度内右对齐。
    struct Sample : public AcqJson::JsonValue
    {
        explicit Sample(double measurement) : value(measurement) {}
        double value;
        void write(AcqJson::Writer &out) const override
        {
            if (!std::isfinite(value)) {
                constexpr char missing[] = "        null";
                out.RawValue(missing, sizeof(missing) - 1, rapidjson::kNullType);
                return;
            }
            if (value == 0.0) {
                constexpr char zero[] = "           0";
                out.RawValue(zero, sizeof(zero) - 1, rapidjson::kNumberType);
                return;
            }

            // 先按六位有效数字舍入成 d.ddddde±NN，再在文本上移位，保留次正规数。
            std::array<char, 16> scientific;
            const auto result = std::to_chars(scientific.data(), scientific.data() + scientific.size(),
                std::abs(value), std::chars_format::scientific, 5);
            if (result.ec != std::errc{}) throw std::system_error(std::make_error_code(result.ec));
            const char *sign = scientific.data() + 8;
            int exponent = 0;
            (void)std::from_chars(*sign == '+' ? sign + 1 : sign, result.ptr, exponent);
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
            out.RawValue(field, sizeof(field) - 1, rapidjson::kNumberType);
        }
    };

    template<class Leaf, std::ranges::viewable_range R>
    static auto numberArray(R &&values)
    {
        return StreamedArray{[values = std::views::all(std::forward<R>(values))](const auto &element) {
            for (const double value : values) element(Leaf{value});
        }};
    }

    template<std::size_t N, class Leaf>
    class JsonNumber final : public AcqJson::JsonValue
    {
    public:
        explicit JsonNumber(std::shared_ptr<const std::array<double, N>> values) noexcept
            : values_(std::move(values)) {}
        void write(AcqJson::Writer &out) const override
        {
            out.StartArray();
            if (values_) {
                for (const double value : *values_) Leaf{value}.write(out);
            }
            out.EndArray();
        }
    private:
        std::shared_ptr<const std::array<double, N>> values_;
    };

    template<std::derived_from<AcqJson::JsonValue> Value>
    static std::shared_ptr<AcqJson::JsonMember> field(std::string key, Value value)
    {
        return std::make_shared<AcqJson::JsonMember>(std::move(key), std::make_unique<Value>(std::move(value)));
    }

    // 两种文件共用帧元信息和通道数组。后台线程持有的数据覆盖整次同步遍历。
    template<std::derived_from<AcqJson::JsonValue> Channels>
    static void writeDocument(const DAQParameters &context, const RxTime at, const std::string *card,
        Channels channels)
    {
        using namespace AcqJson;
        const std::u8string session(context.sessionDir.begin(), context.sessionDir.end());
        const auto filename = (card ? "" : "profile_") + fileStem(at) + ".json";
        StagedFile file(*context.saveRoot / session / filename);
        if (!file.open()) return;
        rapidjson::OStreamWrapper stream(file.stream());
        Writer out(stream);
        try {
            auto metadata = JsonObject<7>{{
                field("session", JsonString{context.sessionDir}),
                field("frameTime", JsonString{timeStem(at)}),
                std::make_shared<JsonMember>("azimuthDeg",
                    context.pose ? std::make_unique<Number>(context.pose->azimuth()) : nullptr),
                std::make_shared<JsonMember>("elevationDeg",
                    context.pose ? std::make_unique<Number>(context.pose->elevation()) : nullptr),
                field("sync", JsonBool{context.sync}),
                field("accumSec", Number{static_cast<double>(context.accumSec)}),
                card ? field("card", JsonString{*card}) : nullptr
            }};
            const JsonDocument document{JsonObject<2>{{
                field("frame", std::move(metadata)), field("channels", std::move(channels))
            }}};
            document.write(out);
        } catch (const std::system_error &error) {
            file.fail("save", error.code());
            return;
        }
        file.commit();
    }

    template<MappingLike Axis>
    static std::array<std::shared_ptr<AcqJson::JsonMember>, 2> axisFields(
        const char *startKey, const char *stepKey, const char *pointsKey)
    {
        if constexpr (Axis::uniform) {
            return {field(startKey, Number{Axis::start}), field(stepKey, Number{Axis::step})};
        } else {
            const auto indices = std::views::iota(std::size_t{0}, static_cast<std::size_t>(Axis::count));
            auto points = indices | std::views::transform([](std::size_t i) { return Axis::at(i); });
            return {field(pointsKey, numberArray<Coordinate>(std::move(points))), nullptr};
        }
    }

    template<class Channel>
    static std::shared_ptr<AcqJson::JsonValue> channelObject(const Channel &channel)
    {
        using namespace AcqJson;
        using Spectrum = std::remove_cvref_t<decltype(*channel.spectrum)>;
        using Range = typename Spectrum::RowAxisType;
        const auto range = axisFields<Range>("startRange", "rangeStep", "ranges");
        const auto frequency = axisFields<typename Spectrum::ColumnAxisType>("startFreq", "freqStep", "freqs");
        const auto wind = axisFields<typename Spectrum::WindType>("startWind", "windStep", "winds");
        return std::make_shared<JsonObject<10>>(std::array{
            field("name", JsonString{channel.name ? channel.name : ""}),
            range[0], range[1], frequency[0], frequency[1], wind[0], wind[1],
            field("spectrum", StreamedArray{[spectrum = channel.spectrum](const auto &row) {
                for (int gate = 0; gate < Range::count; ++gate)
                    row(numberArray<Sample>(spectrum->row(gate)));
            }}),
            field("radialWind", JsonNumber<Range::count, Sample>{Array1D<Range>::shareValues(channel.radialWind)}),
            field("cnr", JsonNumber<Range::count, Number>{Array1D<Range>::shareValues(channel.cnr)})
        });
    }

    template<class Range>
    static auto profileObject(const TimedArray1D<Range, std::optional<LinAlg::Vec3>> &profile, std::string name)
    {
        using namespace AcqJson;
        std::shared_ptr<JsonMember> height, step;
        if constexpr (Range::uniform) {
            height = field("startHeight", Number{profile.start()});
            step = field("heightStep", Number{profile.step()});
        } else {
            const auto indices = std::views::iota(std::size_t{0}, static_cast<std::size_t>(Range::count));
            height = field("heights", numberArray<Coordinate>(indices | std::views::transform(
                [&profile](std::size_t gate) { return profile.position(gate); })));
        }
        const auto winds = profile.values();
        return JsonObject<6>{{
            field("name", JsonString{std::move(name)}), std::move(height), std::move(step),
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
