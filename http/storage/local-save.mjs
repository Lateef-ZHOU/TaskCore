import { downloadZip } from "./client-zip.js";

const stores = ["frames", "profiles"];
const batchSize = 100;

function request(operation) {
    return new Promise((resolve, reject) => {
        operation.onsuccess = () => resolve(operation.result);
        operation.onerror = () => reject(operation.error);
    });
}

async function openDatabase(card) {
    const open = indexedDB.open(card + "-local", 1);
    open.onupgradeneeded = () => {
        for (const store of stores) open.result.createObjectStore(store);
    };
    return request(open);
}

function commit(transaction) {
    return new Promise((resolve, reject) => {
        transaction.oncomplete = resolve;
        transaction.onabort = () => reject(transaction.error ?? new Error("写入已取消"));
    });
}

async function* entries(db, keys) {
    for (const key of keys) {
        const tx = db.transaction(stores);
        const [frame, profile] = await Promise.all(stores.map((store) => request(tx.objectStore(store).get(key))));
        if (!frame) throw new Error("记录已变化，请重新打开导出列表");
        yield { name: key + ".bin", input: frame.bin };
        yield { name: "wind_" + key + ".json", input: frame.wind };
        if (profile) yield { name: "profile_" + key + ".json", input: profile };
    }
}

// 开关只属于当前标签页。同源页面共用已存文件，不共用开启状态。
export function localSave(card) {
    // 配置页的端口可能被另一实例复用，历史记录和导出文件名还要区分实例。
    card = document.body.dataset.instanceId || card;
    const status = document.querySelector("#local-state");
    const count = document.querySelector("#local-count");
    const notice = document.querySelector("#local-notice");
    const dialog = document.querySelector("#local-archive");
    const batches = document.querySelector("#local-batches");
    const download = document.querySelector("#local-download");
    const remove = document.querySelector("#local-delete");
    let db, enabled = false, groups = [];

    function toggle(value) {
        enabled = value;
        status.textContent = value ? "已开启" : "已关闭";
        status.dataset.enabled = String(value);
    }
    function error(reason) {
        notice.textContent = reason.message;
        notice.hidden = false;
        dialog.close();
    }
    async function refresh() {
        const total = await request(db.transaction("frames").objectStore("frames").count());
        count.textContent = total + " 帧";
    }
    async function list() {
        const keys = await request(db.transaction("frames").objectStore("frames").getAllKeys());
        count.textContent = keys.length + " 帧";
        groups = [];
        batches.replaceChildren();
        for (let i = 0; i < keys.length; i += batchSize) {
            const group = keys.slice(i, i + batchSize);
            const time = new Date(Number(group[0].split("_")[0])).toLocaleString();
            batches.add(new Option(time + " 起 · " + group.length + " 帧", String(groups.length)));
            groups.push(group);
        }
        if (groups.length) {
            batches.selectedIndex = groups.length - 1;
            if (!dialog.open) dialog.showModal();
        } else error(new Error("暂无前端保存记录"));
    }

    document.querySelector("#local-start").onclick = () => {
        if (!db) return error(new Error("浏览器存储尚不可用"));
        notice.hidden = true;
        toggle(true);
    };
    document.querySelector("#local-stop").onclick = () => toggle(false);
    document.querySelector("#local-manage").onclick = () => {
        if (!db) return error(new Error("浏览器存储尚不可用"));
        notice.hidden = true;
        list().catch(error);
    };
    document.querySelector("#local-close").onclick = () => dialog.close();
    download.onclick = async () => {
        const keys = groups[batches.selectedIndex];
        download.disabled = remove.disabled = true;
        try {
            const zip = await downloadZip(entries(db, keys)).blob();
            const link = document.createElement("a");
            link.download = card.toUpperCase() + "_" + keys[0].split("_")[0] + "_" + keys.length + ".zip";
            link.href = URL.createObjectURL(zip);
            link.click();
            setTimeout(() => URL.revokeObjectURL(link.href), 60000);
        } catch (reason) { error(reason); }
        finally { download.disabled = remove.disabled = false; }
    };
    remove.onclick = async () => {
        const keys = groups[batches.selectedIndex];
        if (!confirm("确定删除浏览器中选中的 " + keys.length + " 帧及其风速、风廓线文件？此操作无法撤销。")) return;
        try {
            const tx = db.transaction(stores, "readwrite");
            for (const key of keys) for (const store of stores) tx.objectStore(store).delete(key);
            await commit(tx);
            dialog.close();
            await refresh();
        } catch (reason) { error(reason); }
    };

    openDatabase(card).then((database) => {
        db = database;
        toggle(false);
        window.addEventListener("focus", () => refresh().catch(error));
        return refresh();
    }).catch(error);

    return {
        get enabled() { return enabled; },
        async accept({ files, saveError }) {
            try {
                if (saveError) throw new Error(saveError);
                const { key, bin, wind, profile } = files;
                const tx = db.transaction(stores, "readwrite");
                tx.objectStore("frames").put({ bin, wind }, key);
                // 后开的页面可能尚未积满四束，不覆盖另一页已经存下的风廓线。
                if (profile) tx.objectStore("profiles").put(profile, key);
                await commit(tx);
                await refresh();
            } catch (reason) {
                toggle(false);
                error(new Error("前端保存失败：" + reason.message));
            }
        },
    };
}
