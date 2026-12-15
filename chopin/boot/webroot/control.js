"use strict";
const byId = id => document.getElementById(id);
const text = (key, value) => { byId(key).textContent = value; };
const commands = Object.freeze({
    status: "/system/bin/sh /data/adb/modules/chopin_session/panel.sh status",
    off: "/system/bin/sh /data/adb/modules/chopin_session/panel.sh off",
    low: "/system/bin/sh /data/adb/modules/chopin_session/panel.sh low",
    normal: "/system/bin/sh /data/adb/modules/chopin_session/panel.sh normal"
});
const levels = ["off", "low", "normal"];
function readStatus(result) {
    const values = Object.create(null);
    for (const item of String(result).trim().split(/\s+/)) {
        const match = /^([a-z_]+)=([A-Za-z0-9_.+-]+)$/.exec(item);
        if (match) values[match[1]] = match[2];
    }
    if (values.complete !== "1" || !["A","B"].includes(values.slot)) return null;
    return values;
}
function number(x, divisor, digits) {
    return /^\d+$/.test(x) ? (Number(x) / divisor).toFixed(digits) : "—";
}
function draw(v) {
    const primary = v.slot === "A";
    const active = primary && v.active === "1" && v.stopping === "0";
    const canSee = primary && /^[012]$/.test(v.torch);
    const hot = Number(v.cell) >= 420 || Number(v.cell) <= 0;
    const low = Number(v.level) <= 15;
    const guarded = active && v.watchdog === "running";
    text("release", v.release);
    text("slot", primary ? "A 槽 · 6.18 GKI" : "B 槽 · 原内核");
    text("state", primary ? guarded ? "监控中" : "未激活" : "回退系统");
    text("level", number(v.level,1,0));
    text("cell", number(v.cell,10,1));
    text("peak", number(v.peak,1000,1));
    text("watchdog", v.watchdog === "running" ? "运行中" : "未确认");
    text("zones", active ? v.zones+" 个温区" : "—");
    const bigMHz = khz => active && v.big_governor === "schedutil" &&
        Number(khz) >= 400000 && Number(khz) <= 2600000 ?
        Math.round(Number(khz)/1000)+" MHz" : "—";
    text("cpu-now", bigMHz(v.big_now));
    text("cpu-cap", bigMHz(v.big_cap));
    const panel = primary && v.display_timing_ready === "1" &&
        ["60","90","120"].includes(v.display_active_hz);
    const ns = Number(v.display_measured_ns);
    text("display-mode", panel ? v.display_active_hz+" Hz" : "—");
    text("display-hz", panel && ns>7600000 && ns<17500000 ?
        (1e9/ns).toFixed(1)+" Hz" : "—");
    text("completed", panel && v.display_owner==="1" ?
        number(v.display_completed,1,0) : "—");
    text("hub", v.started === "1" ? v.irq_faults === "0" ? "已连接" : "中断异常" : "—");
    text("lamp-state", canSee ? ["已关闭","25 mA","37.5 mA"][Number(v.torch)] : "不可用");
    text("lamp-hint", !primary ? "请在 6.18 系统中使用手电筒。" :
        !canSee ? "当前镜像没有提供灯光接口。" :
        !guarded ? "请等待启动和温度检查完成。" :
        hot || low ? "当前电量或温度不允许开灯。" : "点亮 60 秒后自动关闭。电量低或温度高时会提前关闭。");
    levels.forEach((id,i) => {
        byId(id).disabled = !canSee || (i !== 0 && (!guarded || hot || low));
        byId(id).setAttribute("aria-pressed",String(canSee && i === Number(v.torch)));
    });
}
function update(action) {
    if (!Object.prototype.hasOwnProperty.call(commands,action)) return;
    try {
        const state = readStatus(window.ksu.exec(commands[action]));
        if (!state) throw new Error("unavailable");
        draw(state);
        text("notice","");
    } catch (err) {
        levels.forEach(id => { byId(id).disabled = true; });
        text("state","待确认");
        text("lamp-state","状态未知");
        if (action !== "status") {
            text("notice","切换未确认，请刷新设备状态。");
            setTimeout(() => update("status"),1000);
        } else {
            text("notice","请从本机 BakaSU 的启动控制模块打开此页。");
        }
    }
}
levels.forEach(id => { byId(id).onclick = () => update(id); });
byId("refresh").onclick = () => update("status");
document.addEventListener("visibilitychange", () => {
    if (!document.hidden) update("status");
});
update("status");
setInterval(() => { if (!document.hidden) update("status"); },5000);
