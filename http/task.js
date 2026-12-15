import { readTaskSettings, saveTaskSettings, taskSettingsKey } from "./task-settings.js";

const byId = (id) => document.getElementById(id);
const form = byId("settings");
const gimbal = form.elements.gimbal;
const cards = byId("task-cards");
const devicePhases = { offline: "未连接", connecting: "连接中", online: "已连接", disconnecting: "断开中" };
let socket;
let taskId;

function initialize(devices) {
    gimbal.required = true;
    if (devices.filter(d => d.role === "gimbal").length > 1)
        gimbal.add(new Option("请选择转台", "", true, true));
    for (const { id, name, role } of devices) {
        if (role === "gimbal") {
            gimbal.add(new Option(name, id));
        } else if (role === "acquisition") {
            const label = document.createElement("label");
            label.className = "card-choice";
            const input = document.createElement("input");
            input.type = "checkbox";
            input.name = "cards";
            input.value = id;
            label.append(input, name);
            const status = document.createElement("span");
            status.className = "subtext";
            status.dataset.device = id;
            cards.append(label, status);
        }
    }
    const count = Number(document.querySelector("main").dataset.beams);
    for (let i = 0; i < count; ++i) {
        const label = document.createElement("label");
        label.textContent = `第 ${i + 1} 束世界方位角（°）`;
        const input = document.createElement("input");
        input.type = "number";
        input.name = "azimuth";
        input.step = "any";
        input.required = true;
        input.defaultValue = i * 90;
        label.append(input);
        byId("beams").append(label);
    }
}

function draft() {
    const values = new FormData(form);
    const number = (value) => value === null || value === "" ? null : Number(value);
    return {
        binding: { gimbal: values.get("gimbal"), cards: values.getAll("cards") },
        settings: {
            azimuths: values.getAll("azimuth").map(number), elevation: number(values.get("elevation")),
            accumSec: number(values.get("accum")), settleSec: number(values.get("settle")),
            panSpeed: number(values.get("panSpeed")), tiltSpeed: number(values.get("tiltSpeed")),
        },
    };
}

function restoreSettings() {
    const stored = readTaskSettings(taskId);
    if (!stored) {
        form.reset();
        return;
    }
    const { binding, settings } = stored;
    // 旧草稿引用已移除的设备时要求重选，不能改投第一台或悄悄缩减卡组。
    const options = [...cards.querySelectorAll("input")];
    const validCards = binding.cards.every(id => options.some(input => input.value === id));
    gimbal.value = binding.gimbal ?? "";
    for (const input of options) input.checked = validCards && binding.cards.includes(input.value);
    if (!validCards || (binding.gimbal && !gimbal.value))
        byId("error").textContent = "原设备绑定已失效，请重新选择";
    const { azimuths, elevation, accumSec, settleSec, panSpeed, tiltSpeed } = settings;
    form.querySelectorAll('[name="azimuth"]').forEach((input, index) => { input.value = azimuths[index] ?? ""; });
    for (const [name, value] of Object.entries({ elevation, accum: accumSec, settle: settleSec, panSpeed, tiltSpeed }))
        form.elements[name].value = value ?? "";
}

function deviceStatus(device) {
    if (!device) return "—";
    const { phase, holder } = device;
    const text = devicePhases[phase] ?? phase;
    return holder ? `${text} · ${holder}` : text;
}

function showGimbalStatus() {
    byId("gimbal-state").textContent = gimbal.selectedOptions[0]?.dataset.status ?? "—";
}
gimbal.addEventListener("change", showGimbalStatus);

function show(task, devices) {
    if (!taskId) {
        taskId = task.id;
        initialize(devices);
        restoreSettings();
        byId("binding").disabled = false;
        byId("parameters").disabled = false;
    }
    for (const option of gimbal.options)
        option.dataset.status = deviceStatus(devices.find(({ id }) => id === option.value));
    showGimbalStatus();
    for (const status of cards.querySelectorAll("[data-device]"))
        status.textContent = deviceStatus(devices.find(({ id }) => id === status.dataset.device));
    byId("phase").textContent = task.phase ?? "空闲";
    byId("beam").textContent = task.beam ?? "—";
    byId("delivered").textContent = task.delivered ?? "—";
    byId("scope").textContent = task.scope ?? "—";
    byId("preview").hidden = !task.preview?.length;
    byId("preview-beams").replaceChildren(...(task.preview ?? []).map(({ pan, tilt, valid }) => {
        const beam = document.createElement("li");
        beam.textContent = `水平 ${pan.toFixed(2)}°，俯仰 ${tilt.toFixed(2)}°${valid ? "" : "，超出范围"}`;
        return beam;
    }));
    byId("logs").replaceChildren(...task.logs.slice().reverse().map(({ time, message }) => {
        const line = document.createElement("li");
        line.textContent = `${new Date(time).toLocaleTimeString("zh-CN", { hour12: false })}  ${message}`;
        return line;
    }));
}

function send(command) {
    const feedback = byId("error");
    if (socket?.readyState !== WebSocket.OPEN) {
        feedback.textContent = "任务页连接中断，命令未发送";
        return;
    }
    feedback.textContent = "";
    socket.send(JSON.stringify(command));
}
form.addEventListener("submit", (event) => {
    event.preventDefault();
    if (!taskId) {
        byId("error").textContent = "任务表单正在初始化";
        return;
    }
    const values = draft();
    saveTaskSettings(taskId, values);
    send({ type: event.submitter?.value === "start" ? "start" : "preview", ...values });
});
form.addEventListener("input", () => {
    if (taskId) saveTaskSettings(taskId, draft());
});
window.addEventListener("storage", ({ key }) => {
    if (taskId && (key === null || key === taskSettingsKey(taskId))) {
        restoreSettings();
        showGimbalStatus();
    }
});
byId("stop").addEventListener("click", () => send({ type: "stop" }));

function connect() {
    const url = new URL(`${location.pathname}/updates`, location.href);
    url.protocol = location.protocol === "https:" ? "wss:" : "ws:";
    socket = new WebSocket(url);
    socket.addEventListener("open", () => { byId("connection").textContent = "任务页在线"; });
    socket.addEventListener("message", ({ data }) => {
        const message = JSON.parse(data);
        if (message.type === "state") show(message.task, message.devices);
        if (message.type === "error") byId("error").textContent = message.message;
    });
    socket.addEventListener("close", () => {
        byId("connection").textContent = "任务页连接中断";
        setTimeout(connect, 1500);
    });
}
connect();
