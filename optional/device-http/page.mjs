import { readFileSync } from "node:fs";

// 型号所在目录提供额外控件。宿主提供 /client.js，用于将自身的命令与信号接到页面。
export function deviceRoutes(model, client) {
    const here = name => new URL(name, import.meta.url);
    const read = name => readFileSync(here(name), "utf8");
    const { controls, script, ...config } = model;
    const body = read(model.family + ".html").replace("<!-- MODEL -->", () => readFileSync(controls, "utf8"));
    const html = read("device.html").replace("<!-- BODY -->", () => body)
        .replaceAll("{{title}}", () => model.title)
        .replace("<!-- CONFIG -->", () => JSON.stringify({ ...config, hasControls: !!script }).replaceAll("<", "\\u003c"))
        .replace("{{family}}", model.family);
    return {
        "/": html, "/client.js": client,
        "/device.js": here("device.js"), "/device.css": here("device.css"),
        "/family.js": here(model.family + ".js"),
        ...(script && { "/controls.js": script }),
    };
}
