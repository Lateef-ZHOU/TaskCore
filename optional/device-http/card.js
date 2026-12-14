import { WindMesh } from "./wind-mesh.js";
import { storageControls } from "./storage.js";
import { frameFiles } from "./frame-files.mjs";
import { SpectrumPlot } from "./spectrum.js";
import { RadialProfile } from "./radial-profile.js";
import { WindBarbPlot, profileFields } from "./wind-barbs.js";

const meterAxis = (length, step) => Array.from({ length }, (_, i) => i * step);
const clock = new Intl.DateTimeFormat("zh-CN", { hourCycle: "h23", hour: "2-digit", minute: "2-digit", second: "2-digit" });

function saveFrame(model, header, frames, profiles) {
    const { frameTimeMs, sessionId, frameSeq } = header;
    const originals = frames.map(({ raw }, i) => {
        const { rows, columns } = model.channels[i];
        if (!(raw instanceof Float64Array) || raw.length !== rows * columns)
            throw new Error("缺少完整的原始功率谱");
        return raw;
    });
    const wind = frames.map(({ wind, cnr }, i) => {
        const { name, rows, columns, spacing, binMHz } = model.channels[i];
        return { name, rows, columns, startRange: 0, rangeStep: spacing, startFreq: 0, freqStep: binMHz,
            radialWind: Array.from(wind), cnr: Array.from(cnr) };
    });
    const layers = profiles?.map((layers, i) => ({ name: model.channels[i].name, layers }));
    return frameFiles([frameTimeMs, sessionId, frameSeq].join("_"), model.id, header, originals, wind, layers);
}

function plotPages({ byId, model, report }, local) {
    byId("plots").append(byId("card-plots").content.cloneNode(true));
    const channels = model.channels.map(spec => ({
        ...spec, ranges: meterAxis(spec.rows, spec.spacing), frequencies: meterAxis(spec.columns, spec.binMHz),
    }));
    const low = byId("low"), high = byId("high"), mask = byId("mirror");
    low.max = high.max = model.powerMax;
    const selector = byId("channel");
    if (channels.length > 1) {
        byId("channel-row").hidden = false;
        channels.forEach(({ name }, i) => selector.add(new Option(name, i)));
    }
    let firstTimeMs;
    const fractional = new Intl.DateTimeFormat("zh-CN", {
        hourCycle: "h23", hour: "2-digit", minute: "2-digit", second: "2-digit", fractionalSecondDigits: 3,
    });
    const formatTime = (time, decimals) => firstTimeMs === undefined ? ""
        : (decimals ? fractional : clock).format(firstTimeMs + time * 1000);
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
        byId("plot-title").textContent = kind === "power" ? "3D 功率谱"
            : kind === "mesh" ? "径向风绝对值" : button.textContent;
        byId("scale").hidden = kind !== "mesh";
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
    if (model.truth) {
        const button = document.createElement("button");
        button.dataset.view = "truth";
        button.textContent = "风场真值";
        byId("views").insertBefore(button, byId("channel-row"));
    }
    let selected = channels[0];
    for (const button of byId("views").querySelectorAll("button")) {
        const kind = button.dataset.view;
        button.setAttribute("aria-pressed", "false");
        button.onclick = () => show(selected[kind]);
        for (const channel of channels) {
            const element = document.createElement("div");
            element.className = "plot " + kind;
            element.dataset.channel = channel.name;
            element.hidden = true;
            const page = { channel, button, element, kind, mirror: 0, range: [0, 0] };
            channel[kind] = page;
            byId("layers").append(element);
            if (kind === "radial") {
                element.innerHTML = '<span class="radial-frame"></span><div class="radial-plot"></div>';
                page.plot = new RadialProfile(element, channel.ranges,
                    { wind: [-channel.windMax, channel.windMax], cnr: [-25, 25], zoom: true });
            } else if (kind !== "power") {
                element.innerHTML = '<canvas class="axes" aria-hidden="true"></canvas><div class="viewport"></div>';
                page.plot = kind === "mesh" ? new WindMesh(element, channel.ranges, 300, null, 1, formatTime)
                    : new WindBarbPlot(element, channel.ranges);
            }
        }
    }
    selector.onchange = () => {
        selected = channels[selector.selectedIndex];
        show(selected[active.kind]);
    };
    show(selected.power);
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

    // 先验完所有通道，避免坏帧覆盖其中一路。
    function valid(values, count) {
        return (values instanceof Float32Array || values instanceof Float64Array) && values.length === count;
    }
    let lastTimeMs;
    return {
        channelsReady({ channels: frames, profiles, ...header }) {
            const { frameTimeMs, frameSeq } = header;
            if (!Number.isFinite(frameTimeMs) || frames.length !== channels.length ||
                channels.some(({ rows, columns }, i) => !valid(frames[i]?.spectrum, rows * columns)
                    || !valid(frames[i]?.wind, rows) || !valid(frames[i]?.cnr, rows)) ||
                (profiles && (profiles.length !== channels.length ||
                    channels.some((ch, i) => !valid(profiles[i], ch.rows * profileFields))))) {
                report("通道数据尺寸错误", true);
                return;
            }
            if (local.enabled) {
                try { local.accept({ files: saveFrame(model, header, frames, profiles) }); }
                catch (error) { local.accept({ saveError: error.message }); }
            }
            firstTimeMs ??= frameTimeMs;
            const time = (frameTimeMs - firstTimeMs) / 1000;
            const append = lastTimeMs === undefined || frameTimeMs > lastTimeMs;
            channels.forEach((channel, i) => {
                const { spectrum, wind, cnr } = frames[i];
                channel.values = spectrum instanceof Float32Array ? spectrum : Float32Array.from(spectrum);
                channel.radial.plot.setFrame({ header, wind, cnr });
                if (append) {
                    channel.mesh.plot.append(wind, time);
                    if (profiles) channel.barbs.plot.append(frameTimeMs, profiles[i]);
                }
                drawPower(channel);
            });
            if (append) lastTimeMs = frameTimeMs;
            byId("read-time").textContent = clock.format(frameTimeMs) + " · 帧序 " + frameSeq;
        },
        truthReady({ frameTimeMs, layers }) {
            if (model.truth && Number.isFinite(frameTimeMs) && valid(layers, channels[0].rows * profileFields))
                channels[0].truth.plot.append(frameTimeMs, layers);
        },
    };
}

export function setup(context) {
    const { command, byId, model } = context;
    const { local, receive } = storageControls((action, directory) =>
        command(action, directory === undefined ? {} : { directory }), model.id);
    const accum = byId("accum");
    accum.max = model.accumMax;
    if (model.sendParameters) accum.onchange = () => {
        if (accum.reportValidity()) command("sendParams", { accumSec: accum.valueAsNumber });
    };
    byId("capture").onclick = () => {
        if (accum.reportValidity()) command("startTest", { accumSec: accum.valueAsNumber });
    };
    return {
        ...plotPages(context, local),
        storage: receive,
        disconnected() { receive({ unavailable: true }); },
        state({ capturing, accumSec }) {
            if (capturing !== undefined) byId("capture-state").textContent = capturing ? "采集中" : "空闲";
            if (model.sendParameters && accumSec !== undefined) byId("applied-accum").textContent = accumSec ?? "—";
        },
    };
}
