// SPDX-License-Identifier: Apache-2.0
// Exercise the packaged page's state transitions without a device or a bridge.
const {readFileSync}=require("node:fs");
const vm=require("node:vm");
const assert=require("node:assert/strict");
const code=readFileSync(__dirname+"/../chopin/boot/webroot/control.js","utf8");
const elements=new Map();
function get(id) {
    if (!elements.has(id)) elements.set(id,{setAttribute(k,v){this[k]=v;}});
    return elements.get(id);
}
let status="slot=A release=6.18.67-android17-6-4k level=97 cell=403 peak=54200 " +
           "active=1 stopping=0 watchdog=running zones=17 torch=0 started=1 irq_faults=0 " +
           "display_active_hz=120 display_measured_ns=8234855 display_timing_ready=1 " +
           "big_now=1985000 big_cap=2600000 big_governor=schedutil " +
           "display_owner=1 display_completed=973 complete=1";
const actions=[];
const ctx=vm.createContext({
    document:{getElementById:get,addEventListener(){}},
    window:{ksu:{exec(input) {
        assert.match(input,/^\/system\/bin\/sh \/data\/adb\/modules\/chopin_session\/panel\.sh (status|off|low|normal)$/);
        const action=input.split(" ").pop();
        actions.push(action);
        const levels={off:0,low:1,normal:2};
        if (action!=="status") status=status.replace(/torch=\d/,"torch="+levels[action]);
        return status;
    }}},
    setTimeout(){},setInterval(){}
});
vm.runInContext(code,ctx);
assert.equal(get("level").textContent,"97");
assert.equal(get("cell").textContent,"40.3");
assert.equal(get("peak").textContent,"54.2");
assert.equal(get("display-mode").textContent,"120 Hz");
assert.equal(get("display-hz").textContent,"121.4 Hz");
assert.equal(get("cpu-now").textContent,"1985 MHz");
assert.equal(get("cpu-cap").textContent,"2600 MHz");
assert.equal(get("completed").textContent,"973");
assert.equal(get("low").disabled,false);
get("low").onclick();
assert.equal(get("low")["aria-pressed"],"true");
get("normal").onclick();
assert.equal(get("lamp-state").textContent,"37.5 mA");
status=status.replace("cell=403","cell=421");
get("refresh").onclick();
assert.equal(get("normal").disabled,true);
assert.equal(get("off").disabled,false);
get("off").onclick();
assert.equal(get("lamp-state").textContent,"已关闭");
status="slot=B release=4.14.357 level=92 cell=390 complete=1";
get("refresh").onclick();
assert.equal(get("display-hz").textContent,"—");
assert.equal(get("completed").textContent,"—");
assert.equal(get("low").disabled,true);
assert.equal(get("off").disabled,true);
status="slot=A level=97";
get("refresh").onclick();
assert.equal(get("normal").disabled,true);
assert.deepEqual(actions,["status","low","normal","status","off","status","status"]);
console.log("Local control page: A, torch modes, warm battery, B and incomplete reads passed");
