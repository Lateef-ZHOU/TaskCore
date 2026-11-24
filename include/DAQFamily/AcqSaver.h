#pragma once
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
//   键名英文；浮点数 6 位有效数字；缺测（NaN / 无朝向）写 null；通道顺序与名称取自采集帧。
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
            writeFrame(context, at, channels, card);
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
            writeWindProfiles(context, at, channels, names);
        }).detach();
    }

private:
    [[nodiscard]] static std::chrono::local_time<std::chrono::milliseconds> calendarTime(const RxTime at)
    {
        return std::chrono::current_zone()->to_local(std::chrono::time_point_cast<std::chrono::milliseconds>(at));
    }

    // 逐段写入的 JSON 输出；只覆盖本格式用到的值类型。
    class Writer
    {
    public:
        explicit Writer(std::filesystem::path path) : path_(std::move(path)) {}
        ~Writer()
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
        void raw(const char *text) { file_ << text; }
        void key(const char *name) { file_ << '"' << name << "\":"; }
        void text(const std::string &utf8)
        {
            std::string escaped;
            escaped.reserve(utf8.size() + 2);
            escaped.push_back('"');
            constexpr char hex[] = "0123456789abcdef";
            for (const char byte : utf8) {
                const auto code = static_cast<unsigned char>(byte);
                if (byte == '\\' || byte == '"') {
                    escaped.push_back('\\');
                    escaped.push_back(byte);
                } else if (code < 0x20) {
                    escaped.append("\\u00");
                    escaped.push_back(hex[code >> 4]);
                    escaped.push_back(hex[code & 0x0f]);
                } else {
                    escaped.push_back(byte);
                }
            }
            escaped.push_back('"');
            file_ << escaped;
        }
        void number(const double value, const int precision = 6)
        {
            if (!std::isfinite(value)) {
                raw("null");
                return;
            }
            // general 使用有效数字，独立于进程区域设置；正负零统一写 0。
            std::array<char, 32> buffer;
            const auto result = std::to_chars(buffer.data(), buffer.data() + buffer.size(),
                value == 0.0 ? 0.0 : value, std::chars_format::general, precision);
            if (result.ec == std::errc{})
                file_.write(buffer.data(), result.ptr - buffer.data());
            else
                file_.setstate(std::ios::failbit);
        }
        template<class Values>
        void numbers(const Values &values, const int precision = 6)
        {
            file_.put('[');
            bool first = true;
            for (const double value : values) {
                if (!first) file_.put(',');
                number(value, precision);
                first = false;
            }
            file_.put(']');
        }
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
    private:
        static std::string utf8Path(const std::filesystem::path &path)
        {
            const auto bytes = path.generic_u8string();
            return {bytes.begin(), bytes.end()};
        }
        bool fail(const char *stage, const std::error_code &ec) const
        {
            std::osyncstream(std::cerr) << "Cannot " << stage << " acquisition file: " << utf8Path(path_)
                << " (" << ec.message() << ')' << std::endl;
            return false;
        }
        std::filesystem::path path_, staging_;
        std::ofstream file_;
    };

    // 帧级公共信息（与通道无关）。
    static void writeFrameInfo(Writer &out, const DAQParameters &context, const RxTime at)
    {
        out.key("frame");
        out.raw("{");
        out.key("session"); out.text(context.sessionDir); out.raw(",");
        out.key("frameTime"); out.text(timeStem(at)); out.raw(",");
        out.key("azimuthDeg"); out.number(context.pose ? context.pose->azimuth() : std::nan("")); out.raw(",");
        out.key("elevationDeg"); out.number(context.pose ? context.pose->elevation() : std::nan("")); out.raw(",");
        out.key("sync"); out.raw(context.sync ? "true" : "false"); out.raw(",");
        out.key("accumSec"); out.number(context.accumSec);
    }

    // [独立线程] 每帧一个 JSON；通道按元组顺序写出。
    template <class... Channels>
    static void writeFrame(const DAQParameters &context, const RxTime at,
        const std::tuple<Channels...> &channels, const std::string &card)
    {
        const std::u8string session(context.sessionDir.begin(), context.sessionDir.end());
        Writer out(*context.saveRoot / session / (fileStem(at) + ".json"));
        if (!out.open()) return;
        out.raw("{");
        writeFrameInfo(out, context, at);
        out.raw(",");
        out.key("card"); out.text(card);
        out.raw("},");
        out.key("channels");
        out.raw("[");
        bool first = true;
        std::apply([&](const auto &...channel) { (writeChannel(out, channel, first), ...); }, channels);
        out.raw("]}");
        out.commit();
    }

    // 轴一律写成「起点 + 步长」；非线性映射改写逐点坐标数组。
    template<MappingLike Axis>
    static auto axisValues()
    {
        return std::views::iota(std::size_t{0}, static_cast<std::size_t>(Axis::count))
            | std::views::transform([](std::size_t index) { return Axis::at(index); });
    }

    // 一路通道：三条轴、功率谱、径向风与 CNR。
    template<class Channel>
    static void writeChannel(Writer &out, const Channel &channel, bool &first)
    {
        using Spectrum = std::remove_cvref_t<decltype(*channel.spectrum)>;
        using Range = typename Spectrum::RowAxisType;
        using Frequency = typename Spectrum::ColumnAxisType;
        using Wind = typename Spectrum::WindType;
        if (!first) out.raw(",");
        first = false;
        out.raw("{");
        out.key("name"); out.text(channel.name ? channel.name : ""); out.raw(",");
        const auto &spectrum = *channel.spectrum;
        if constexpr (Range::uniform)
        {
            out.key("startRange"); out.number(Range::start); out.raw(",");
            out.key("rangeStep"); out.number(Range::step); out.raw(",");
        }
        else
        {
            out.key("ranges"); out.numbers(axisValues<Range>(), std::numeric_limits<double>::max_digits10); out.raw(",");
        }
        if constexpr (Frequency::uniform)
        {
            out.key("startFreq"); out.number(Frequency::start); out.raw(",");
            out.key("freqStep"); out.number(Frequency::step); out.raw(",");
        }
        else
        {
            out.key("freqs"); out.numbers(axisValues<Frequency>(), std::numeric_limits<double>::max_digits10); out.raw(",");
        }
        if constexpr (Wind::uniform)
        {
            out.key("startWind"); out.number(Wind::start); out.raw(",");
            out.key("windStep"); out.number(Wind::step); out.raw(",");
        }
        else
        {
            out.key("winds"); out.numbers(axisValues<Wind>(), std::numeric_limits<double>::max_digits10); out.raw(",");
        }
        out.key("spectrum");
        out.raw("[");
        for (int row = 0; row < Range::count; ++row) {
            if (row) out.raw(",");
            out.numbers(spectrum.row(row));
        }
        out.raw("],");
        out.key("radialWind"); if (channel.radialWind) out.numbers(*channel.radialWind); else out.raw("[]"); out.raw(",");
        out.key("cnr"); if (channel.cnr) out.numbers(*channel.cnr); else out.raw("[]");
        out.raw("}");
    }

    // [独立线程] 同步点一份风廓线 JSON；风向为气象来向，0–360°。
    template<std::size_t NameCount, class... Ranges>
    static void writeWindProfiles(const DAQParameters &context, const RxTime at,
        const std::tuple<std::shared_ptr<const TimedArray1D<Ranges, std::optional<LinAlg::Vec3>>>...> &channels,
        const std::array<std::string, NameCount> &names)
    {
        const std::u8string session(context.sessionDir.begin(), context.sessionDir.end());
        Writer out(*context.saveRoot / session / ("profile_" + fileStem(at) + ".json"));
        if (!out.open()) return;
        out.raw("{");
        writeFrameInfo(out, context, at);
        out.raw("},");
        out.key("channels");
        out.raw("[");
        bool first = true;
        std::size_t nameIndex = 0;
        const auto writeChannel = [&]<class Range>(const std::shared_ptr<const TimedArray1D<Range, std::optional<LinAlg::Vec3>>> &pointer) {
            const auto index = nameIndex++;
            if (!pointer) return;
            const auto &profile = *pointer;
            if (!first) out.raw(",");
            first = false;
            out.raw("{");
            out.key("name");
            if (index < names.size()) out.text(names[index]);
            else out.raw("\"\"");
            out.raw(",");
            if constexpr (Range::uniform)
            {
                out.key("startHeight"); out.number(profile.start()); out.raw(",");
                out.key("heightStep"); out.number(profile.step()); out.raw(",");
            }
            else
            {
                const auto height = [&profile](std::size_t gate) { return profile.position(gate); };
                out.key("heights"); out.numbers(std::views::iota(std::size_t{0}, static_cast<std::size_t>(Range::count))
                    | std::views::transform(height), std::numeric_limits<double>::max_digits10); out.raw(",");
            }
            out.key("horizontalDirectionDeg"); out.numbers(profile.values() | std::views::transform([](const auto &wind) {
                if (!wind) return std::numeric_limits<double>::quiet_NaN();
                double from = std::atan2(-wind->x(), -wind->y()) * 180.0 / std::numbers::pi;
                if (from < 0.0) from += 360.0;
                if (from >= 360.0) from -= 360.0;
                return from;
            })); out.raw(",");
            out.key("horizontalSpeed"); out.numbers(profile.values() | std::views::transform([](const auto &wind) {
                return wind ? std::hypot(wind->x(), wind->y()) : std::numeric_limits<double>::quiet_NaN();
            })); out.raw(",");
            out.key("verticalSpeed"); out.numbers(profile.values() | std::views::transform([](const auto &wind) {
                return wind ? wind->z() : std::numeric_limits<double>::quiet_NaN();
            }));
            out.raw("}");
        };
        std::apply([&](const auto &...p) { (writeChannel(p), ...); }, channels);
        out.raw("]}");
        out.commit();
    }
};
