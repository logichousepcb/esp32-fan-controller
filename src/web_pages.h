#pragma once
#include <pgmspace.h>

#define COMMON_HEAD R"HTML(<meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<style>
:root{--bg:#0f1216;--card:#181d24;--line:#2a313b;--fg:#e7ebf0;--mute:#8b95a3;--acc:#3fa9f5;--ok:#3ecf8e;--bad:#f25f5c}
@media (prefers-color-scheme:light){:root{--bg:#f3f5f8;--card:#fff;--line:#dde2e8;--fg:#1a2028;--mute:#6a7480;--acc:#1677d2;--ok:#1a9e63;--bad:#d23b38}}
*{box-sizing:border-box}body{margin:0;background:var(--bg);color:var(--fg);font:15px/1.45 system-ui,-apple-system,Segoe UI,Roboto,sans-serif}
.wrap{max-width:760px;margin:0 auto;padding:20px 16px 40px}
header{display:flex;align-items:center;justify-content:space-between;gap:12px;margin-bottom:18px}
h1{font-size:20px;margin:0;font-weight:650}h2{font-size:15px;margin:0 0 12px;color:var(--mute);font-weight:600;text-transform:uppercase;letter-spacing:.06em}
nav a{color:var(--mute);text-decoration:none;margin-left:14px;font-size:14px}nav a:hover{color:var(--fg)}
.card{background:var(--card);border:1px solid var(--line);border-radius:14px;padding:18px;margin-bottom:14px}
.grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(260px,1fr));gap:14px}.grid .card{margin:0}
.muted{color:var(--mute)}.small{font-size:13px}
input[type=text],input[type=password],select{width:100%;padding:10px 12px;border-radius:9px;border:1px solid var(--line);background:var(--bg);color:var(--fg);font:inherit;margin:4px 0 12px}
button{padding:10px 16px;border-radius:9px;border:0;background:var(--acc);color:#fff;font:inherit;font-weight:600;cursor:pointer}
button.ghost{background:transparent;border:1px solid var(--line);color:var(--fg)}button.danger{background:var(--bad)}
button:disabled{opacity:.5;cursor:default}
label{font-size:13px;color:var(--mute)}
.msg{margin-top:10px;font-size:14px}.ok{color:var(--ok)}.err{color:var(--bad)}
</style>)HTML"

const char PAGE_MAIN[] PROGMEM = R"HTML(<!doctype html><html><head><title>Fan Controller</title>)HTML" COMMON_HEAD R"HTML(
<style>
.fan-top{display:flex;align-items:center;justify-content:space-between}
.rpm{font-size:44px;font-weight:700;font-variant-numeric:tabular-nums;letter-spacing:-.02em;margin:6px 0 0}
.rpm small{font-size:15px;color:var(--mute);font-weight:500;margin-left:6px}
.icon{width:46px;height:46px;color:var(--acc)}
.spin{animation:spin linear infinite}@keyframes spin{to{transform:rotate(360deg)}}
.row{display:flex;align-items:center;gap:12px;margin-top:16px}
.pct{min-width:52px;text-align:right;font-weight:650;font-variant-numeric:tabular-nums}
input[type=range]{flex:1;accent-color:var(--acc);height:28px}
.presets{display:flex;gap:6px;margin-top:10px}.presets button{flex:1;padding:6px 0;font-size:13px}
.info{display:grid;grid-template-columns:repeat(auto-fit,minmax(130px,1fr));gap:10px 16px}
.info div span{display:block;font-size:12px;color:var(--mute)}
.dot{display:inline-block;width:8px;height:8px;border-radius:50%;background:var(--ok);margin-right:6px}.dot.off{background:var(--bad)}
</style></head><body><div class="wrap">
<header><h1><span id="dot" class="dot"></span>Fan Controller</h1><nav><a href="/wifi">Wi-Fi</a><a href="/update">Firmware</a></nav></header>
<div class="grid" id="fans"></div>
<div class="card" style="margin-top:14px"><h2>Device</h2><div class="info">
<div><span>Host</span><b id="host">-</b></div><div><span>IP</span><b id="ip">-</b></div>
<div><span>Network</span><b id="ssid">-</b></div><div><span>Signal</span><b id="rssi">-</b></div>
<div><span>Uptime</span><b id="up">-</b></div><div><span>Firmware</span><b id="ver">-</b></div></div></div>
</div>
<script>
const N=2,ui=[],busy=[0,0],pend=[null,null],lastTx=[0,0];
const fanSvg='<svg class="icon" viewBox="0 0 24 24" fill="currentColor"><path d="M12 11a1 1 0 1 0 0 2 1 1 0 0 0 0-2zm.5-9C17 2 17 5.5 15 8l-1.3 1.6c.9.4 1.6 1.1 2 2L17.3 10C19.8 8 23 8 23 12.5S19.5 18 17 16l-1.6-1.3a4 4 0 0 1-2 2l1.6 1.6C17 20.8 17 23 12.5 23S6 19.5 8 17l1.3-1.6a4 4 0 0 1-2-2L5.7 15C3.2 17 1 17 1 12.5S4.5 6 7 8l1.6 1.3a4 4 0 0 1 2-2L9 5.7C7 3.2 8 2 12.5 2z"/></svg>';
const box=document.getElementById('fans');
for(let i=0;i<N;i++){
  const c=document.createElement('div');c.className='card';
  c.innerHTML=`<div class="fan-top"><div><h2>Fan ${i+1}</h2><div class="rpm"><span>-</span><small>RPM</small></div></div>${fanSvg}</div>
  <div class="row"><input type="range" min="0" max="100" step="1"><div class="pct">-</div></div>
  <div class="presets">${[0,25,50,75,100].map(v=>`<button class="ghost" data-v="${v}">${v}%</button>`).join('')}</div>`;
  box.appendChild(c);
  const r=c.querySelector('input'),p=c.querySelector('.pct');
  ui[i]={rpm:c.querySelector('.rpm span'),r,p,icon:c.querySelector('.icon')};
  const set=v=>{r.value=v;p.textContent=v+'%';send(i,v)};
  r.addEventListener('input',()=>{busy[i]=Date.now();set(r.value)});
  r.addEventListener('change',()=>{busy[i]=Date.now();set(r.value)});
  c.querySelectorAll('.presets button').forEach(b=>b.onclick=()=>{busy[i]=Date.now();set(b.dataset.v)});
}
function send(i,v){ // throttle to ~6 req/s per fan, always deliver last value
  pend[i]=v;const now=Date.now();
  if(now-lastTx[i]<150){clearTimeout(send['t'+i]);send['t'+i]=setTimeout(()=>send(i,pend[i]),160);return}
  lastTx[i]=now;const val=pend[i];
  fetch('/api/fan',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:`id=${i}&duty=${val}`}).catch(()=>{});
}
const fmtUp=s=>{const d=Math.floor(s/86400),h=Math.floor(s%86400/3600),m=Math.floor(s%3600/60);return (d?d+'d ':'')+h+'h '+m+'m'};
async function poll(){
  try{
    const j=await (await fetch('/api/status',{cache:'no-store'})).json();
    j.fans.forEach((f,i)=>{
      ui[i].rpm.textContent=f.rpm.toLocaleString();
      if(Date.now()-busy[i]>1500){ui[i].r.value=f.duty;ui[i].p.textContent=f.duty+'%'}
      if(f.rpm>0){ui[i].icon.classList.add('spin');ui[i].icon.style.animationDuration=Math.max(0.15,Math.min(3,300/f.rpm*2))+'s'}
      else ui[i].icon.classList.remove('spin');
    });
    host.textContent=j.host+'.local';ip.textContent=j.ip;ssid.textContent=j.ssid+(j.ap?' (AP)':'');
    rssi.textContent=j.ap?'-':j.rssi+' dBm';up.textContent=fmtUp(j.uptime);ver.textContent='v'+j.version;
    dot.className='dot';
  }catch(e){dot.className='dot off'}
  setTimeout(poll,1000);
}
poll();
</script></body></html>)HTML";

const char PAGE_WIFI[] PROGMEM = R"HTML(<!doctype html><html><head><title>Wi-Fi Setup</title>)HTML" COMMON_HEAD R"HTML(
<style>
.nets{max-height:280px;overflow:auto;border:1px solid var(--line);border-radius:10px;margin-bottom:14px}
.net{display:flex;justify-content:space-between;padding:10px 12px;cursor:pointer;border-bottom:1px solid var(--line)}
.net:last-child{border-bottom:0}.net:hover,.net.sel{background:color-mix(in srgb,var(--acc) 14%,transparent)}
.bars{color:var(--mute);font-size:13px;font-variant-numeric:tabular-nums}
.actions{display:flex;gap:10px;flex-wrap:wrap}
</style></head><body><div class="wrap">
<header><h1>Wi-Fi Setup</h1><nav><a href="/control">Fans</a><a href="/update">Firmware</a></nav></header>
<div class="card"><h2>Choose a network</h2>
<div class="nets" id="nets"><div class="net muted">Scanning…</div></div>
<form id="f">
<label>Network name (SSID)</label><input type="text" name="ssid" id="ssid" maxlength="32" required autocomplete="off">
<label>Password</label><input type="password" name="pass" id="pass" maxlength="64" autocomplete="off">
<label><input type="checkbox" onclick="pass.type=this.checked?'text':'password'"> Show password</label><br><br>
<label>Device hostname (http://<i>name</i>.local)</label><input type="text" name="host" id="hostIn" maxlength="31" value="fancontroller">
<div class="actions"><button type="submit">Save &amp; connect</button><button type="button" class="ghost" onclick="scan()">Rescan</button></div>
<div class="msg" id="msg"></div></form></div>
<div class="card"><h2>Reset</h2><p class="muted small">Forget saved Wi-Fi and reboot into setup mode. You can also hold the BOOT button for 5 seconds.</p>
<button class="danger" onclick="reset()">Forget Wi-Fi</button></div>
</div>
<script>
const $=id=>document.getElementById(id);
fetch('/api/status').then(r=>r.json()).then(j=>{$('hostIn').value=j.host}).catch(()=>{});
function bars(r){return r>-55?'▂▄▆█':r>-67?'▂▄▆':r>-78?'▂▄':'▂'}
async function scan(){
  $('nets').innerHTML='<div class="net muted">Scanning…</div>';
  for(let k=0;k<40;k++){
    try{const j=await (await fetch('/api/scan',{cache:'no-store'})).json();
      if(!j.scanning){render(j.networks);return}}catch(e){}
    await new Promise(r=>setTimeout(r,500));
  }
  $('nets').innerHTML='<div class="net muted">Scan failed — enter SSID manually</div>';
}
function render(list){
  if(!list.length){$('nets').innerHTML='<div class="net muted">No networks found</div>';return}
  $('nets').innerHTML='';
  list.forEach(n=>{const d=document.createElement('div');d.className='net';
    const s=document.createElement('span');s.textContent=(n.open?'':'🔒 ')+n.ssid;
    const b=document.createElement('span');b.className='bars';b.textContent=bars(n.rssi)+' '+n.rssi+' dBm';
    d.append(s,b);d.onclick=()=>{document.querySelectorAll('.net').forEach(x=>x.classList.remove('sel'));d.classList.add('sel');$('ssid').value=n.ssid;$('pass').focus()};
    $('nets').appendChild(d)});
}
$('f').onsubmit=async e=>{
  e.preventDefault();const m=$('msg');m.className='msg';m.textContent='Saving…';
  try{const r=await fetch('/api/wifi',{method:'POST',body:new URLSearchParams(new FormData($('f')))});const j=await r.json();
    if(j.ok){m.className='msg ok';m.innerHTML='Saved. The device is rebooting and joining <b>'+$('ssid').value.replace(/</g,'&lt;')+'</b>.<br>Reconnect this phone/PC to that network and open <b>http://'+j.host+'.local</b> (or check your router for its IP). If it can\'t connect, the setup hotspot will come back.'}
    else{m.className='msg err';m.textContent=j.err||'Failed'}}
  catch(err){m.className='msg err';m.textContent='Request failed'}
};
async function reset(){if(!confirm('Forget Wi-Fi settings and reboot?'))return;
  await fetch('/api/wifi/reset',{method:'POST'}).catch(()=>{});$('msg').textContent='Rebooting into setup mode…'}
scan();
</script></body></html>)HTML";

const char PAGE_UPDATE[] PROGMEM = R"HTML(<!doctype html><html><head><title>Firmware Update</title>)HTML" COMMON_HEAD R"HTML(
<style>.bar{height:10px;background:var(--line);border-radius:6px;overflow:hidden;margin:14px 0 4px}.bar div{height:100%;width:0;background:var(--acc);transition:width .2s}
input[type=file]{margin:6px 0 14px;color:var(--fg)}</style></head><body><div class="wrap">
<header><h1>Firmware Update</h1><nav><a href="/control">Fans</a><a href="/wifi">Wi-Fi</a></nav></header>
<div class="card"><h2>Upload firmware</h2>
<p class="muted small">Current version: <b id="ver">-</b>. Select the <code>firmware.bin</code> built by PlatformIO (<code>.pio/build/usb/firmware.bin</code>).</p>
<input type="file" id="file" accept=".bin"><br><button id="go" onclick="up()">Upload &amp; flash</button>
<div class="bar"><div id="bar"></div></div><div class="small muted" id="pct"></div><div class="msg" id="msg"></div></div>
<div class="card"><h2>Restart</h2><button class="ghost" onclick="fetch('/api/restart',{method:'POST'});msg.textContent='Restarting…'">Restart device</button></div>
</div>
<script>
fetch('/api/status').then(r=>r.json()).then(j=>ver.textContent='v'+j.version).catch(()=>{});
function up(){
  const f=file.files[0];if(!f){msg.className='msg err';msg.textContent='Choose a .bin file first';return}
  go.disabled=true;msg.className='msg';msg.textContent='Uploading…';
  const fd=new FormData();fd.append('firmware',f,f.name);
  const x=new XMLHttpRequest();x.open('POST','/update');
  x.upload.onprogress=e=>{if(e.lengthComputable){const p=Math.round(e.loaded/e.total*100);bar.style.width=p+'%';pct.textContent=p+'%'}};
  x.onload=()=>{let j={};try{j=JSON.parse(x.responseText)}catch(e){}
    if(x.status==200&&j.ok){msg.className='msg ok';msg.textContent='Update successful — rebooting…';
      let t=12;const iv=setInterval(()=>{msg.textContent='Update successful — reloading in '+(--t)+'s';if(t<=0){clearInterval(iv);location.href='/'}},1000)}
    else{msg.className='msg err';msg.textContent='Update failed: '+(j.err||x.status);go.disabled=false}};
  x.onerror=()=>{msg.className='msg err';msg.textContent='Upload error';go.disabled=false};
  x.send(fd);
}
</script></body></html>)HTML";
