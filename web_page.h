// web_page.h — telefondan kontrol sayfası (esp-saat.local)
#pragma once
#include <pgmspace.h>

const char INDEX_HTML[] PROGMEM = R"rawliteral(<!DOCTYPE html>
<html lang="tr"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>esp-saat</title>
<style>
:root{--bg:#111;--card:#1c1c1e;--fg:#eee;--mut:#8e8e93;--acc:#0a84ff}
*{box-sizing:border-box}body{margin:0;font-family:-apple-system,system-ui,sans-serif;background:var(--bg);color:var(--fg)}
main{max-width:520px;margin:auto;padding:12px}
h1{font-size:20px;margin:8px 4px}h2{font-size:13px;color:var(--mut);text-transform:uppercase;margin:0 0 10px}
.card{background:var(--card);border-radius:14px;padding:14px;margin-bottom:12px}
.grid{display:grid;grid-template-columns:1fr 1fr;gap:8px}
button{background:#2c2c2e;color:var(--fg);border:0;border-radius:10px;padding:12px 8px;font-size:15px}
button.on{background:var(--acc)}button:active{opacity:.7}
.row{display:flex;align-items:center;justify-content:space-between;gap:8px;margin:8px 0}
input,select{background:#2c2c2e;color:var(--fg);border:0;border-radius:8px;padding:8px;font-size:15px}
input[type=text]{width:100%}input[type=number]{width:72px}input[type=range]{flex:1}
.stat{display:grid;grid-template-columns:1fr 1fr;gap:6px;font-size:14px}.stat b{font-size:20px;display:block}
small{color:var(--mut)}label{font-size:15px}
</style></head><body><main>
<h1>esp-saat</h1>

<div class="card"><h2>Durum</h2><div class="stat">
<div>İç ortam<b id="in">–</b></div><div>Dış hava<b id="out">–</b></div>
</div><p><small id="meta">yükleniyor…</small></p></div>

<div class="card"><h2>Ekran</h2>
<div class="row"><label>Otomatik döngü</label><input type="checkbox" id="mode" onchange="set({mode:this.checked?'rotate':'fixed'})"></div>
<div class="grid" id="screens"></div>
<div class="grid" style="margin-top:8px"><button onclick="set({screen:'prev'})">◀ Önceki</button><button onclick="set({screen:'next'})">Sonraki ▶</button></div>
</div>

<div class="card"><h2>Döngü ayarları</h2>
<div id="mask"></div>
<div class="row"><label>Ekran başına süre (sn)</label><input type="number" id="rot" min="3" max="120" onchange="set({rotate_sec:this.value})"></div>
<small>Saat ekranı bu sürenin iki katı kalır.</small></div>

<div class="card"><h2>Parlaklık ve gece</h2>
<div class="row"><label>Parlaklık</label><input type="range" id="con" min="1" max="255" onchange="set({contrast:this.value})"></div>
<div class="row"><label>Ekranı ters çevir</label><input type="checkbox" id="flip" onchange="set({flip:this.checked?1:0})"></div>
<div class="row"><label>Gece modu</label><select id="nm" onchange="set({night_mode:this.value})">
<option value="0">Kapalı</option><option value="1">Kıs</option><option value="2">Ekranı kapat</option></select></div>
<div class="row"><label>Başlangıç / bitiş saati</label><span><input type="number" id="ns" min="0" max="23" onchange="set({night_start:this.value})"> – <input type="number" id="ne" min="0" max="23" onchange="set({night_end:this.value})"></span></div>
<small>Gece modunda sayfadan bir işlem yapınca ekran 2 dakika normale döner.</small></div>

<div class="card"><h2>Mesaj göster</h2>
<input type="text" id="msg" maxlength="90" placeholder="Ekranda kayacak yazı">
<div class="row"><label>Süre (sn)</label><input type="number" id="msgs" value="60" min="5" max="3600">
<button onclick="send('/api/message',{text:msg.value,sec:msgs.value})">Gönder</button>
<button onclick="send('/api/message',{text:'',sec:0})">Temizle</button></div></div>

<div class="card"><h2>Bağlantı</h2>
<label>Veri sunucusu 1 – Pi (Flask /add_data)</label><input type="text" id="srv">
<label>Veri sunucusu 2 – Dell 7577 (boş bırakılırsa gönderilmez)</label><input type="text" id="srv2" placeholder="http://IP:5000/add_data">
<div class="row"><label>Konum adı</label><input type="text" id="loc" style="width:55%"></div>
<div class="row"><label>Sunucuya gönderim (dk)</label><input type="number" id="pm" min="1" max="120"></div>
<div class="row"><label>Hava durumu güncelleme (dk)</label><input type="number" id="wm" min="10" max="120"></div>
<div class="grid"><button onclick="set({server:srv.value,server2:srv2.value,location:loc.value,post_min:pm.value,weather_min:wm.value})">Kaydet</button>
<button onclick="send('/api/refresh',{})">Havayı şimdi çek</button></div></div>

</main><script>
const NAMES=['Saat','Tarih','İç sıcaklık','İç nem','Dış hava','İç – Dış','Sıcaklık grafiği','Nem grafiği'];
const $=id=>document.getElementById(id);let st=null,editing=false;
document.addEventListener('focusin',e=>{if(e.target.type=='text'||e.target.type=='number')editing=true});
document.addEventListener('focusout',()=>{editing=false});
function q(o){return new URLSearchParams(o).toString()}
async function send(p,o){try{const r=await fetch(p+'?'+q(o));render(await r.json())}catch(e){$('meta').textContent='bağlantı hatası'}}
function set(o){send('/api/set',o)}
function f1(v){return v==null?'–':v.toFixed(1)}
function render(s){st=s;
 $('in').textContent=f1(s.in_temp)+'°  %'+(s.in_hum==null?'–':Math.round(s.in_hum));
 $('out').textContent=f1(s.out_temp)+'°  %'+(s.out_hum==null?'–':Math.round(s.out_hum));
 let age=s.weather_age_s<0?'yok':Math.round(s.weather_age_s/60)+' dk önce';
 $('meta').textContent=s.time+' · hava: '+age+' · gönderim Pi: '+(s.last_post_code||'–')+' Dell: '+(s.server2?(s.last_post_code2||'–'):'kapalı')+' · '+s.ip+' · RSSI '+s.rssi+' · açık '+Math.round(s.uptime_s/3600)+' sa';
 $('mode').checked=s.mode=='rotate';
 let g='';NAMES.forEach((n,i)=>g+=`<button class="${i==s.current?'on':''}" onclick="set({screen:${i}})">${n}</button>`);$('screens').innerHTML=g;
 let m='';NAMES.forEach((n,i)=>m+=`<div class="row"><label>${n}</label><input type="checkbox" ${s.screens>>i&1?'checked':''} onchange="toggleMask(${i},this.checked)"></div>`);$('mask').innerHTML=m;
 $('con').value=s.contrast;$('flip').checked=s.flip==1;$('nm').value=s.night_mode;
 if(!editing){$('rot').value=s.rotate_sec;$('ns').value=s.night_start;$('ne').value=s.night_end;
  $('srv').value=s.server;$('srv2').value=s.server2;$('loc').value=s.location;$('pm').value=s.post_min;$('wm').value=s.weather_min;}
}
function toggleMask(i,on){let m=st.screens;m=on?(m|1<<i):(m&~(1<<i));set({screens:m})}
send('/api/state',{});setInterval(()=>{if(!editing)send('/api/state',{})},5000);
</script></body></html>)rawliteral";
