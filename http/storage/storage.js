import { localSave } from "./local-save.mjs";

// 兼容业务进程仍以部署位置称呼保存端的报错。
const feedback = text => (text || "").replaceAll("板端", "后端");

const markup = `
<link rel="stylesheet" href="/storage.css">
<details id="storage-controls" class="device-section" open hidden>
    <summary>后端保存</summary>
    <div class="device-section-body">
        <dl class="readouts">
            <div><dt>原始功率谱</dt><dd id="saving">等待回报</dd></div>
            <div><dt>保存目录</dt><dd id="save-directory">等待回报</dd></div>
        </dl>
        <button id="choose-directory" type="button">选择目录</button>
        <div class="button-row">
            <button id="save-start" type="button">开启保存</button>
            <button id="save-stop" type="button" class="stop-button">关闭保存</button>
        </div>
        <div class="capacity-row">
            <output id="capacity">可用空间未知</output>
            <button id="refresh-storage" type="button">刷新容量</button>
        </div>
        <p id="storage-notice" class="notice" role="status" hidden></p>
    </div>
</details>
<dialog id="directory-picker" aria-labelledby="directory-title">
    <h2 id="directory-title">选择后端保存目录</h2>
    <p id="browse-path"></p>
    <div id="folders"></div>
    <div class="button-row">
        <button type="button" id="use-directory">使用此目录</button>
        <button type="button" id="cancel-directory">取消</button>
    </div>
</dialog>
<details id="local-controls" class="device-section" open>
    <summary>前端保存</summary>
    <div class="device-section-body">
        <dl class="readouts">
            <div><dt>当前标签页</dt><dd id="local-state">正在打开浏览器存储</dd></div>
            <div><dt>浏览器已存</dt><dd id="local-count">—</dd></div>
        </dl>
        <div class="button-row">
            <button type="button" id="local-start">开启保存</button>
            <button type="button" id="local-stop" class="stop-button">关闭保存</button>
        </div>
        <button type="button" id="local-manage">导出与管理</button>
        <p>原谱 BIN · 径向风与 CNR、风廓线 JSON</p>
        <p id="local-notice" class="notice" role="status" hidden></p>
    </div>
</details>
<dialog id="local-archive" aria-labelledby="local-title">
    <h2 id="local-title">前端保存记录</h2>
    <p>每批最多 100 帧。下载后保留记录，清理浏览器数据前请先导出。</p>
    <select id="local-batches" aria-label="导出批次"></select>
    <button type="button" id="local-download">下载 ZIP</button>
    <div class="button-row">
        <button type="button" id="local-delete" class="stop-button">删除所选批次</button>
        <button type="button" id="local-close">返回</button>
    </div>
</dialog>`;

export function storageControls(command, card) {
    document.getElementById("storage").outerHTML = markup;
    const local = localSave(card);
    const section = document.querySelector("#storage-controls");
    const saving = document.querySelector("#saving");
    const directory = document.querySelector("#save-directory");
    const capacity = document.querySelector("#capacity");
    const warning = document.querySelector("#storage-notice");
    const picker = document.querySelector("#directory-picker");
    const path = document.querySelector("#browse-path");
    const folders = document.querySelector("#folders");
    document.querySelector("#choose-directory").onclick = () => command("listDirectories");
    document.querySelector("#use-directory").onclick = () => {
        command("saveDirectory", path.textContent);
        picker.close();
    };
    document.querySelector("#cancel-directory").onclick = () => picker.close();
    document.querySelector("#save-start").onclick = () => command("startSaving");
    document.querySelector("#save-stop").onclick = () => command("stopSaving");
    document.querySelector("#refresh-storage").onclick = () => command("storageStatus");

    function folderButton(name, directory) {
        const button = document.createElement("button");
        button.type = "button";
        button.textContent = name;
        button.onclick = () => command("listDirectories", directory);
        folders.append(button);
    }
    function receive(message) {
        if (message.type === "directories") {
            path.textContent = message.directory;
            folders.replaceChildren();
            if (message.parent) folderButton("↑ 上一级", message.parent);
            for (const item of message.directories) folderButton(item.name, item.path);
            if (!picker.open) picker.showModal();
            return;
        }
        if (message.type === "storageError") {
            picker.close();
            warning.textContent = feedback(message.message);
            warning.hidden = false;
            return;
        }
        section.hidden = !!message.unavailable;
        if (section.hidden) { picker.close(); return; }
        saving.textContent = message.saving ? "已开启" : "已关闭";
        saving.dataset.enabled = String(message.saving);
        directory.textContent = message.directory || "未选择";
        const gib = (bytes) => (bytes / 2 ** 30).toFixed(2);
        capacity.textContent = message.total > 0
            ? `可用 ${gib(message.available)} / ${gib(message.total)} GiB · 约 ${Math.floor(message.available / message.frameBytes)} 帧`
            : "可用空间未知";
        warning.textContent = feedback(message.failure);
        warning.hidden = !message.failure;
    }
    return { local, receive };
}
