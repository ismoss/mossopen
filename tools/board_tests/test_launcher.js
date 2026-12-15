// Executes the real launcher: capability hiding, control changes, navigation and the update flow.
const fs = require('node:fs'), vm = require('node:vm'), assert = require('node:assert/strict');
let screen, state={available:false,enabled:false,brightness:50,warmth:50};
const info={scale:100,version:'0.0.45',firmwareUpdates:true,font:'builtin'};
// 假的固件接口：记录谁被调用，状态由测试自己摆。/ Fake firmware API: records calls, the test sets the state.
let fwState={state:'idle'}, fwCalls=[];
const context = vm.createContext({
  // os.t / os.lang: the firmware's translation (here Chinese, placeholders filled in).
  os:{t:(s,a)=>a?s.replace(/\{(\w+)\}/g,(m,k)=>a[k]===undefined?m:String(a[k])):s,lang:()=>'zh',install:()=>[],startPage:()=>'',apps:()=>[],info:()=>info,
    wallpaper:{get:()=>''}, display:{scale:()=>100,textDepth:()=>0,tarot:()=>false,smooth:()=>true,textSize:()=>1,homeFull:()=>false,lockStyle:()=>1,lockPin:()=>false,mainRefresh:()=>0,signature:()=>'',setScale:()=>{},setTextSize:()=>{},setTextDepth:()=>{},setSmooth:()=>{},setTarot:()=>{},setHomeFull:()=>{},setLockStyle:()=>{},setLockPin:()=>{},setSignature:()=>{},setMainRefresh:()=>{},panelRepair:()=>true},
    host:{status:()=>({host:'',ssid:'',paired:false,hasHost:false,wifiAlways:false})},
    frontlight:{get:()=>({...state}),set:v=>{Object.assign(state,v);return true;}},
    recents:()=>[],power:{get:()=>({idle:0,mode:0,pickup:false})},
    time:{get:()=>({now:0,zone:0,zones:{},valid:false,auto:false})},
    firmware:{status:()=>fwState,check:()=>{fwCalls.push('check');fwState={state:'checking'};},
      apply:()=>{fwCalls.push('apply');fwState={state:'running',done:0,total:0};},abort:()=>{fwCalls.push('abort');}}},
  storage:{get:(key,fallback)=>fallback},app:{onBack:()=>{},onKey:()=>{}},
  setInterval:()=>0,clearInterval:()=>{},ui:{render:tree=>{screen=tree;}},Date,console
});
vm.runInContext(fs.readFileSync('main/apps/launcher.js','utf8'),context);
vm.runInContext("go('settings')",context);
assert(!screen.body.some(row=>row.text==='前光'));
state.available=true;
vm.runInContext("go('settings')",context);
const entry=screen.body.find(row=>row.text==='前光');
assert(entry, 'supported board must expose frontlight settings');
state.brightness=37;state.warmth=64;
entry.onTap(); assert.equal(screen.title,'前光');
const offGrid=screen.body.filter(row=>row.type==='tabs');
assert.equal(offGrid[0].value,2);assert.equal(offGrid[1].value,3);
assert.equal(state.brightness,37);assert.equal(state.warmth,64);
const toggle=screen.body.find(row=>row.text==='开启前光'); assert.equal(toggle.type,'toggle'); toggle.onChange(); assert(state.enabled);
screen.body.filter(row=>row.type==='tabs')[0].onChange(2); assert.equal(state.brightness,25);
screen.body.filter(row=>row.type==='tabs')[1].onChange(3); assert.equal(state.warmth,75);
console.log('Launcher capability and frontlight controls passed');

// 升级入口是设置里的独立一行，不在「关于」里；点进去先是「检查更新」，不下载。
// Updating is its own row in Settings, not under About; entering asks first and downloads nothing.
fwState={state:'idle'};
vm.runInContext("go('settings')",context);
const upRow=screen.body.find(row=>row.text==='系统更新');
assert(upRow, 'settings must carry its own update row');
upRow.onTap(); assert.equal(screen.title,'固件更新');
const checkBtn=screen.body.find(row=>row.type==='button');
assert.equal(checkBtn.text,'检查更新');
fwCalls=[];
checkBtn.onTap();
assert.deepEqual(fwCalls,['check'],'checking must not install anything');

// 查到新版本：先摆版本和更新内容，等用户点「立即更新」才下载。
// A newer version is shown with its notes first; the download waits for 「立即更新」.
fwState={state:'available',version:'0.0.45',notes:'修好了翻页残影'};
vm.runInContext("ota = os.firmware.status(); draw()",context);
assert(screen.body.some(row=>row.value==='0.0.45'));
assert(screen.body.some(row=>row.text==='修好了翻页残影'));
const goBtn=screen.body.find(row=>row.type==='button');
assert.equal(goBtn.text,'立即更新');
fwCalls=[];
goBtn.onTap();
assert.deepEqual(fwCalls,['apply'],'installing starts only from the confirm button');
console.log('Update flow asks first and shows the notes');

// 没有更新内容时也得有话说，不能空一块。/ Missing notes still say something.
fwState={state:'available',version:'0.0.45'};
vm.runInContext("ota = os.firmware.status(); draw()",context);
assert(screen.body.some(row=>row.text==='（没有写更新内容）'));

info.firmwareUpdates=false;
fwState={state:'idle'};
vm.runInContext("ota = null; go('update')",context);
assert(!screen.body.some(row=>row.text==='检查更新'));
assert(screen.body.some(row=>String(row.text).includes('测试固件')));
console.log('Experimental board does not offer the Pico firmware updater');


