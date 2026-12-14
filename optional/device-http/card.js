import { SpectrumPlot } from "./spectrum.js";
import { RadialProfile } from "./radial-profile.js";
import { WindBarbPlot, profileFields } from "./wind-barbs.js";

const meterAxis = (length, step) => Array.from({ length }, (_, i) => i * step);
const clock = new Intl.DateTimeFormat("zh-CN", { hourCycle: "h23", hour: "2-digit", minute: "2-digit", second: "2-digit" });

function plotPages({ byId, model, report }) {
    byId("plots").append(byId("card-plots").content.cloneNode(true));
    const channels = model.channels.map(spec => ({
        ...spec, ranges: meterAxis(spec.rows, spec.spacing), frequencies: meterAxis(spec.columns, spec.binMHz),
    }));
    const low = byId("low"), high = byId("high"), mask = byId("mirror");
    low.max = high.max = model.powerMax;
    let active;
    function show(page) {
        if (active) {
            active.element.hidden = true;
            active.button.setAttribute("aria-pressed", "false");
        }
        active = page;
        const { button, element, channel, kind, mirror, range } = page;
        button.setAttribute("aria-pressed", "true");
        element.hidden = false;
        byId("plot-title").textContent = button.textContent;
        byId("shape").textContent = channel.rows + " 门 × " + channel.columns + " 频点";
        byId("range").hidden = kind !== "power";
        byId("mask").hidden = kind === "truth";
        [low.value, high.value] = range;
        mask.max = channel.ranges.at(-2);
        mask.value = mirror;
        if (kind === "power") drawPower(channel);
        if (kind === "radial") page.plot.draw();
    }
    function drawPower(channel) {
        const page = channel.power;
        if (active !== page || !channel.values) return;
        if (!page.plot) {
            page.plot = new SpectrumPlot(page.element, channel.ranges, channel.frequencies, [channel.values]);
            page.plot.setFirstGate(Math.ceil(page.mirror / channel.spacing));
            page.plot.setRange(...page.range);
        }
        // 首帧也走纹理上传，后续用同一网格刷新。隐藏时仅等待最新帧。
        page.plot.setSpectrum(channel.values);
        channel.values = null;
    }
    function add(channel, kind, name) {
        const element = document.createElement("div");
        element.className = "plot " + kind;
        element.hidden = true;
        const button = document.createElement("button");
        button.type = "button";
        button.textContent = (channels.length > 1 ? channel.name + " · " : "") + name;
        button.setAttribute("aria-pressed", "false");
        const page = { channel, button, element, kind, mirror: 0, range: [0, 0] };
        channel[kind] = page;
        byId("views").append(button);
        byId("layers").append(element);
        button.onclick = () => show(page);
        if (kind === "radial") {
            element.innerHTML = '<span class="radial-frame"></span><div class="radial-plot"></div>';
            page.plot = new RadialProfile(element, channel.ranges,
                { wind: [-channel.windMax, channel.windMax], cnr: [-25, 25], zoom: true });
        } else if (kind === "barbs" || kind === "truth") {
            element.innerHTML = '<canvas class="axes" aria-hidden="true"></canvas><div class="viewport"></div>';
            page.plot = new WindBarbPlot(element, channel.ranges);
        }
    }
    for (const ch of channels) add(ch, "power", "功率谱");
    for (const ch of channels) add(ch, "radial", "径向风与 CNR");
    for (const ch of channels) add(ch, "barbs", "风廓线");
    if (model.truth) add(channels[0], "truth", "风场真值");
    show(channels[0].power);
    byId("range").onchange = () => {
        const a = low.valueAsNumber, b = high.valueAsNumber;
        if (!low.reportValidity() || !high.reportValidity() || a > b || (a !== b && Math.fround(a) === Math.fround(b))) {
            [low.value, high.value] = active.range;
            report("请检查功率上下限", true);
            return;
        }
        active.range = [a, b];
        active.plot?.setRange(a, b);
        report(a === b ? "已切换为自动量程" : "已应用功率量程 " + a + " – " + b);
    };
    mask.onchange = () => {
        if (!mask.reportValidity()) { mask.value = active.mirror; return; }
        active.mirror = mask.valueAsNumber;
        active.plot?.setFirstGate(Math.ceil(active.mirror / active.channel.spacing));
    };

    // 三张图共享同帧数据。先验完所有通道，避免坏帧覆盖其中一路。
    function valid(values, count) {
        return (values instanceof Float32Array || values instanceof Float64Array) && values.length === count;
    }
    function append(time, profiles, kind) {
        if (!Number.isFinite(time) || profiles.length !== channels.length ||
            channels.some((ch, i) => !valid(profiles[i], ch.rows * profileFields))) {
            report("风廓线尺寸错误", true);
            return;
        }
        channels.forEach((ch, i) => ch[kind].plot.append(time, profiles[i]));
    }
    return {
        channelsReady({ frameTimeMs, frameSeq, channels: frames }) {
            if (!Number.isFinite(frameTimeMs) || frames.length !== channels.length ||
                channels.some(({ rows, columns }, i) => !valid(frames[i]?.spectrum, rows * columns)
                    || !valid(frames[i]?.wind, rows) || !valid(frames[i]?.cnr, rows))) {
                report("采集帧尺寸错误", true);
                return;
            }
            channels.forEach((channel, i) => {
                const { spectrum, wind, cnr } = frames[i];
                channel.values = spectrum instanceof Float32Array ? spectrum : Float32Array.from(spectrum);
                channel.radial.plot.setFrame({ header: { frameTimeMs, frameSeq }, wind, cnr });
                drawPower(channel);
            });
            byId("read-time").textContent = clock.format(frameTimeMs) + " · 帧序 " + frameSeq;
        },
        profilesReady({ frameTimeMs, profiles }) { append(frameTimeMs, profiles, "barbs"); },
        truthReady({ frameTimeMs, layers }) {
            if (model.truth) append(frameTimeMs, [layers], "truth");
        },
    };
}

export function setup(context) {
    const { command, byId, model } = context;
    const accum = byId("accum");
    accum.max = model.accumMax;
    if (model.sendParameters) accum.onchange = () => {
        if (accum.reportValidity()) command("sendParams", { accumSec: accum.valueAsNumber });
    };
    byId("capture").onclick = () => {
        if (accum.reportValidity()) command("startTest", { accumSec: accum.valueAsNumber });
    };
    return {
        ...plotPages(context),
        state({ capturing, accumSec, saving, directory }) {
            if (capturing !== undefined) byId("capture-state").textContent = capturing ? "采集中" : "空闲";
            if (model.sendParameters && accumSec !== undefined) byId("applied-accum").textContent = accumSec ?? "—";
            if (saving !== undefined) byId("saving").textContent = saving ? "已开启" : "已关闭";
            if (directory !== undefined) byId("directory").textContent = directory || "未选择";
        },
        directories({ directory, parent, directories }) {
            const dialog = byId("folders");
            const list = byId("folder-list");
            byId("folder-path").textContent = directory;
            list.replaceChildren();
            function entry(label, path) {
                const button = document.createElement("button");
                button.textContent = label;
                button.onclick = () => command("listDirectories", { directory: path });
                list.append(button);
            }
            if (parent) entry("↑ 上一级", parent);
            for (const item of directories) entry(item.name, item.path);
            byId("choose-folder").onclick = () => {
                if (command("saveDirectory", { directory })) dialog.close();
            };
            if (!dialog.open) dialog.showModal();
        },
    };
}
