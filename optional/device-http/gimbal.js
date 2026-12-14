import { createTrend, clock } from "./trend.js";

const series = [
    { field: "pan", label: "水平", color: "#58daca", wraps: true },
    { field: "tilt", label: "俯仰", color: "#f3b77a" },
    { field: "azimuth", label: "方位", color: "#8ca9ff", wraps: true },
    { field: "elevation", label: "高度", color: "#eb98bb", wraps: true },
];

export function setup({ byId, command, numeric }) {
    const plots = byId("plots");
    plots.innerHTML = '<section class="panel"><header><h2>角度趋势</h2><div id="legend"></div></header><div id="angles"></div></section>';
    for (const { label, color } of series) {
        const key = document.createElement("span");
        key.style.setProperty("--color", color);
        key.textContent = label;
        byId("legend").append(key);
    }
    const draw = createTrend({ plot: byId("angles"), series, unit: "°", range: [0, 360], zoom: true });
    const history = [];
    const speeds = [...document.querySelectorAll("#limits input")];
    for (const group of document.querySelectorAll("[data-position], #mounting")) {
        const inputs = [...group.querySelectorAll("input"), ...(group.dataset.position ? speeds : [])];
        group.onchange = () => {
            if (inputs.every(field => field.reportValidity()))
                command(group.dataset.position ?? "mount", numeric(inputs));
        };
    }
    byId("stop").onclick = () => command("stop");

    return {
        state({ mounting }) {
            if (!mounting) return;
            const values = [];
            for (const input of byId("mounting").querySelectorAll("input")) {
                const value = mounting[input.name];
                if (document.activeElement !== input) input.value = value;
                values.push(value.toFixed(2));
            }
            byId("mount-readback").textContent = values.join(" / ");
        },
        sample({ time, values }) {
            for (const { field } of series) {
                const value = values[field];
                byId(field).textContent = Number.isFinite(value) ? value.toFixed(2) + "°" : "—";
            }
            history.push({ time, values });
            if (history.length > 300) history.shift();
            draw(history);
            byId("read-time").textContent = "回报时间 " + clock.format(time);
        },
    };
}
