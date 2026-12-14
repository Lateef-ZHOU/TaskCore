// 各卡在显示前交入完整通道。按门顺序保存原谱，JSON 只取派生结果。
function profileChannel({ name, layers }) {
    const horizontalDirectionDeg = [], horizontalSpeed = [], verticalSpeed = [];
    for (let i = 0; i < layers.length; i += 4) {
        const east = layers[i + 1], north = layers[i + 2];
        const from = Math.atan2(-east, -north) * 180 / Math.PI;
        horizontalDirectionDeg.push((from + 360) % 360);
        horizontalSpeed.push(Math.hypot(east, north));
        verticalSpeed.push(layers[i + 3]);
    }
    return { name, startHeight: layers[0], heightStep: layers[4] - layers[0],
        horizontalDirectionDeg, horizontalSpeed, verticalSpeed };
}

export function frameFiles(key, card, header, originals, wind, profiles) {
    if (new Uint8Array(new Uint16Array([1]).buffer)[0] !== 1) throw new Error("原谱保存需要小端运行环境");
    const date = new Date(Number(header.frameTimeMs));
    const frame = {
        session: header.sessionId, frameSeq: String(header.frameSeq), frameTimeMs: Number(header.frameTimeMs),
        frameTime: new Date(date.getTime() - date.getTimezoneOffset() * 60000).toISOString().replace("T", " ").slice(0, -1),
        azimuthDeg: header.pose?.azimuthDeg ?? null, elevationDeg: header.pose?.elevationDeg ?? null,
        sync: header.sync, accumSec: header.accumSec, card,
    };
    const json = channels => new Blob([JSON.stringify({ frame, channels })], { type: "application/json" });
    return {
        key, bin: new Blob(originals, { type: "application/octet-stream" }),
        wind: json(wind), profile: profiles ? json(profiles.map(profileChannel)) : null,
    };
}
