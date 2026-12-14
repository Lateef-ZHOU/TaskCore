import { setup } from "./family.js";

const byId = id => document.getElementById(id);
export const model = JSON.parse(byId("model").textContent);
const controlsModule = model.hasControls ? await import("./controls.js") : null;
const phases = { online: "已连接", connecting: "连接中", offline: "未连接", disconnecting: "断开中" };

function report(message, error = false) {
    const output = byId("feedback");
    output.textContent = message;
    output.classList.toggle("error", error);
    const list = byId("logs");
    const line = document.createElement("li");
    line.textContent = new Date().toLocaleTimeString("zh-CN", { hour12: false }) + "  " + message;
    line.classList.toggle("error", error);
    list.prepend(line);
    if (list.children.length > 50) list.lastChild.remove();
}

// 只提交当前操作，不缓存待发送命令。连接、保存、占用及标定均由宿主通知。
export function mount(send, { mode = "" } = {}) {
    byId("mode").textContent = mode;
    const endpoint = byId("endpoint");
    const row = byId("endpoint-row");
    if (model.endpoint) {
        row.hidden = false;
        row.querySelector("span").textContent = model.endpoint.label;
    }
    function command(action, values = {}) {
        try {
            send({ action, values });
            return true;
        } catch (error) {
            report(error.message, true);
            return false;
        }
    }
    byId("connect").onclick = () => {
        if (!model.endpoint) command("open");
        else if (endpoint.reportValidity()) command("open", { [model.endpoint.key]: Number(endpoint.value) });
    };
    for (const button of document.querySelectorAll("[data-action]"))
        button.onclick = () => command(button.dataset.action);
    // 原生 change 处理离焦，回车显式结束编辑。
    document.addEventListener("keydown", event => {
        if (event.key === "Enter" && event.target.matches("input[type=number]") && !event.isComposing) {
            event.preventDefault();
            event.target.blur();
        }
    });
    const numeric = inputs => Object.fromEntries(inputs.map(input => [input.name, input.valueAsNumber]));
    const context = { model, command, byId, report, numeric };
    const family = setup(context);
    const controls = controlsModule?.setupControls(context);
    return {
        ...family,
        state(value) {
            if (value.endpoints && model.endpoint) {
                const options = value.endpoints.map((name, index) => new Option(name, index));
                endpoint.replaceChildren(...options);
                endpoint.selectedIndex = value.selected ?? (options.length ? 0 : -1);
            }
            if (value.phase) {
                byId("link").dataset.phase = value.phase;
                byId("phase").textContent = phases[value.phase] ?? value.phase;
                if (value.phase === "offline") byId("holder").textContent = "";
                if (value.phase !== "online") byId("connected").textContent = "—";
                else if (!model.endpoint) byId("connected").textContent = model.title;
            }
            if (value.interfaceName !== undefined && value.phase !== "offline")
                byId("connected").textContent = value.interfaceName || "—";
            if (value.holder !== undefined) byId("holder").textContent = value.holder ? " · " + value.holder + "占用" : "";
            family.state(value);
            controls?.state?.(value);
        },
        log: report,
        disconnected() {
            family.disconnected?.();
            controls?.disconnected?.();
            byId("link").dataset.phase = "disconnected";
            byId("phase").textContent = "服务已断开";
            byId("holder").textContent = "";
            byId("connected").textContent = "—";
            report("连接中断，未确认的操作不会重发", true);
        },
    };
}
