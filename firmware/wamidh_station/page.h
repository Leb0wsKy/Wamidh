// Interface web de la station, servie par l'ESP32 sur http://192.168.4.1/
// Tout est dans ce fichier (HTML + CSS + JS) : le réseau de la station n'a pas Internet,
// donc aucune police, bibliothèque ou carte externe.
#pragma once

const char PAGE_HTML[] PROGMEM = R"rawliteral(<!DOCTYPE html>
<html lang="fr">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Wamidh · Station</title>
<style>
:root{--bg:#f4f2ee;--card:#fff;--ink:#1d1d1b;--mute:#6b6a66;--line:#e3e0d9;
--ok:#2f7d4f;--alert:#c98a00;--fire:#c8321e;--down:#7b7b7b;--lost:#5b2a86}
*{box-sizing:border-box}
body{margin:0;font-family:system-ui,-apple-system,"Segoe UI",Roboto,sans-serif;background:var(--bg);color:var(--ink)}
header{display:flex;align-items:center;gap:12px;padding:12px 20px;background:var(--ink);color:#fff}
header b{font-size:18px;letter-spacing:.3px}
header .sub{color:#bdbab3;font-size:14px}
header .right{margin-left:auto;display:flex;gap:14px;align-items:center;font-size:14px}
.dot{width:10px;height:10px;border-radius:50%;display:inline-block;background:#888;margin-right:6px}
.dot.on{background:#4cc27a}.dot.off{background:#e0533d}
#band{display:flex;align-items:center;gap:16px;padding:18px 20px;font-size:18px;min-height:76px}
#band.calm{background:#e6efe8;color:#1f4d31}
#band.fire{background:var(--fire);color:#fff;animation:pulse 1s infinite}
#band.acked{background:#f6e3b4;color:#5a3d00}
@keyframes pulse{50%{background:#a3200f}}
#band .big{font-size:24px;font-weight:700}
#band button{margin-left:auto}
button{font:inherit;font-weight:600;border:0;border-radius:10px;padding:12px 22px;cursor:pointer}
.b-ack{background:#fff;color:var(--fire);font-size:20px;padding:14px 28px}
.b-close{background:var(--ink);color:#fff}
main{display:grid;grid-template-columns:minmax(0,2fr) minmax(280px,1fr);gap:16px;padding:16px 20px}
@media (max-width:860px){main{grid-template-columns:1fr}}
.card{background:var(--card);border:1px solid var(--line);border-radius:14px;padding:16px}
.card h2{margin:0 0 12px;font-size:15px;text-transform:uppercase;letter-spacing:.6px;color:var(--mute)}
.node{border-left:6px solid var(--ok);margin-bottom:14px}
.node.ALERT{border-color:var(--alert)}.node.FIRE{border-color:var(--fire)}
.node.OFFLINE{border-color:var(--down)}.node.LOST_PROBABLY_BURNED{border-color:var(--lost)}
.nhead{display:flex;align-items:baseline;gap:10px;margin-bottom:12px}
.nhead .name{font-size:20px;font-weight:700}
.badge{font-size:13px;font-weight:700;padding:3px 10px;border-radius:99px;color:#fff;background:var(--ok)}
.badge.ALERT{background:var(--alert)}.badge.FIRE{background:var(--fire)}
.badge.OFFLINE{background:var(--down)}.badge.LOST_PROBABLY_BURNED{background:var(--lost)}
.nhead .seen{margin-left:auto;color:var(--mute);font-size:14px}
.grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(120px,1fr));gap:10px}
.m{background:#faf9f6;border:1px solid var(--line);border-radius:10px;padding:10px}
.m .k{font-size:12px;color:var(--mute)}
.m .v{font-size:22px;font-weight:700;margin-top:2px;font-variant-numeric:tabular-nums}
.m .v small{font-size:13px;font-weight:500;color:var(--mute)}
.bar{height:6px;background:var(--line);border-radius:3px;margin-top:6px;overflow:hidden}
.bar i{display:block;height:100%;background:var(--ok)}
.charts{display:grid;grid-template-columns:1fr 1fr;gap:10px;margin-top:12px}
@media (max-width:560px){.charts{grid-template-columns:1fr}}
canvas{width:100%;height:90px;background:#faf9f6;border:1px solid var(--line);border-radius:10px}
.ck{font-size:12px;color:var(--mute);margin:0 0 4px}
.link{font-size:13px;color:var(--mute);margin-top:10px}
.empty{color:var(--mute);padding:30px 0;text-align:center}
#journal{list-style:none;margin:0;padding:0;max-height:520px;overflow:auto}
#journal li{display:flex;gap:10px;padding:7px 0;border-bottom:1px solid var(--line);font-size:14px}
#journal time{color:var(--mute);font-variant-numeric:tabular-nums;flex:none}
#journal li.l1{color:#8a5d00}#journal li.l2{color:var(--fire);font-weight:600}
.legend{font-size:13px;color:var(--mute);line-height:1.7}
</style>
</head>
<body>
<header>
  <b>Wamidh</b><span class="sub">Station · Protection civile — الحماية المدنية</span>
  <div class="right"><span><span id="cx" class="dot"></span><span id="cxt">connexion…</span></span><span id="clock"></span></div>
</header>
<div id="band" class="calm"><span class="big">Aucun feu</span></div>
<main>
  <section>
    <div id="nodes"><div class="card empty">En attente du premier message d'un nœud forêt…</div></div>
  </section>
  <aside>
    <div class="card"><h2>Journal</h2><ul id="journal"></ul></div>
    <div class="card" style="margin-top:16px"><h2>Station</h2>
      <div class="legend" id="sta"></div>
      <div class="legend" style="margin-top:8px">LED rapide + buzzer = feu non pris en compte · LED fixe = pris en compte · LED lente = alerte · flash toutes les 2 s = nœud muet.<br>Bouton BOOT de la station : appui = prendre en compte, 3 s = clôturer.</div>
    </div>
  </aside>
</main>
<script>
const NAMES={NORMAL:"Normal",ALERT:"Alerte",FIRE:"FEU",OFFLINE:"Hors ligne",LOST_PROBABLY_BURNED:"Perdu (brûlé ?)"};
const $=id=>document.getElementById(id);
let busy=false;
function hms(d){return d.toLocaleTimeString("fr-FR",{hour12:false})}
function dur(s){s=Math.max(0,s|0);const m=Math.floor(s/60);return m?m+" min "+String(s%60).padStart(2,"0")+" s":s+" s"}
function ago(s){return s<2?"à l'instant":"il y a "+dur(s)}
function esc(t){return String(t).replace(/[&<>"]/g,c=>({"&":"&amp;","<":"&lt;",">":"&gt;",'"':"&quot;"}[c]))}

function spark(cv,data,color,min,max){
  const r=window.devicePixelRatio||1,w=cv.clientWidth,h=cv.clientHeight;
  cv.width=w*r;cv.height=h*r;const c=cv.getContext("2d");c.scale(r,r);c.clearRect(0,0,w,h);
  if(data.length<2)return;
  let lo=min??Math.min(...data),hi=max??Math.max(...data);if(hi-lo<1e-6){hi+=1;lo-=1}
  c.strokeStyle=color;c.lineWidth=2;c.beginPath();
  data.forEach((v,i)=>{const x=6+i*(w-12)/(data.length-1),y=h-8-(v-lo)*(h-16)/(hi-lo);i?c.lineTo(x,y):c.moveTo(x,y)});
  c.stroke();c.fillStyle="#6b6a66";c.font="11px system-ui";c.fillText(hi.toFixed(1),6,12);c.fillText(lo.toFixed(1),6,h-2);
}

function band(i){
  const b=$("band");
  if(!i.active){b.className="calm";b.innerHTML='<span class="big">Aucun feu</span><span>Tous les nœuds sont surveillés</span>';return}
  if(!i.acked){
    b.className="fire";
    b.innerHTML='<span class="big">FEU — capteur '+i.first_node+'</span><span>Incident '+i.id+' · depuis '+dur(i.since_s)+(i.nodes>1?' · '+i.nodes+' capteurs touchés':'')+'</span><button class="b-ack" onclick="act(\'ack\')">Prendre en compte</button>';
  }else{
    b.className="acked";
    b.innerHTML='<span class="big">Incident '+i.id+' pris en compte</span><span>capteur '+i.first_node+' · en '+dur(i.ack_after_s)+' · ouvert depuis '+dur(i.since_s)+'</span><button class="b-close" onclick="act(\'close\')">Clôturer l\'incident</button>';
  }
}

function nodeCard(n){
  const p=Math.round(n.fire_prob*100),pc=p>=70?"var(--fire)":p>=40?"var(--alert)":"var(--ok)";
  const bc=n.battery_v<3.3?"var(--fire)":n.battery_v<3.6?"var(--alert)":"var(--ok)";
  const bp=Math.max(0,Math.min(100,(n.battery_v-3.0)/(4.2-3.0)*100));
  return '<div class="card node '+n.state+'" id="n'+n.id+'">'+
  '<div class="nhead"><span class="name">Nœud forêt '+n.id+'</span><span class="badge '+n.state+'">'+NAMES[n.state]+'</span><span class="seen">'+ago(n.age_s)+'</span></div>'+
  '<div class="grid">'+
   '<div class="m"><div class="k">Probabilité de feu</div><div class="v">'+p+' <small>%</small></div><div class="bar"><i style="width:'+p+'%;background:'+pc+'"></i></div></div>'+
   '<div class="m"><div class="k">Température</div><div class="v">'+n.temp_c+' <small>°C</small></div></div>'+
   '<div class="m"><div class="k">Humidité</div><div class="v">'+n.rh_pct+' <small>%</small></div></div>'+
   '<div class="m"><div class="k">Gaz (ratio / base)</div><div class="v">'+n.gas_ratio+'</div><div class="k">&lt; 1 = fumée</div></div>'+
   '<div class="m"><div class="k">Flamme IR</div><div class="v" style="color:'+(n.flame?"var(--fire)":"var(--ok)")+'">'+(n.flame?"OUI":"non")+'</div></div>'+
   '<div class="m"><div class="k">Batterie</div><div class="v">'+n.battery_v+' <small>V</small></div><div class="bar"><i style="width:'+bp+'%;background:'+bc+'"></i></div></div>'+
  '</div>'+
  '<div class="charts"><div><p class="ck">Température (°C), dernières mesures</p><canvas id="ct'+n.id+'"></canvas></div>'+
  '<div><p class="ck">Probabilité de feu (%)</p><canvas id="cp'+n.id+'"></canvas></div></div>'+
  '<div class="link">Liaison WiFi : '+n.received+' reçus · '+n.lost+' perdus · '+n.rejected+' rejetés'+(n.rssi?' · signal '+n.rssi+' dBm':'')+'</div></div>';
}

async function refresh(){
  if(busy)return;busy=true;
  try{
    const r=await fetch("/api/status",{cache:"no-store"});const s=await r.json();
    $("cx").className="dot on";$("cxt").textContent="station connectée";
    band(s.incident);
    const order={FIRE:0,LOST_PROBABLY_BURNED:1,ALERT:2,OFFLINE:3,NORMAL:4};
    const ns=s.nodes.sort((a,b)=>order[a.state]-order[b.state]||a.id-b.id);
    $("nodes").innerHTML=ns.length?ns.map(nodeCard).join(""):'<div class="card empty">En attente du premier message d\'un nœud forêt…</div>';
    ns.forEach(n=>{spark($("ct"+n.id),n.hist_t,"#c8321e");spark($("cp"+n.id),n.hist_p.map(v=>v*100),"#c98a00",0,100)});
    const now=Date.now();
    $("journal").innerHTML=s.journal.map(l=>'<li class="l'+l.level+'"><time>'+hms(new Date(now-l.age_s*1000))+'</time><span>'+esc(l.text)+'</span></li>').join("");
    $("sta").innerHTML="Réseau : <b>"+esc(s.ssid)+"</b> · appareils connectés : "+s.clients+"<br>En marche depuis "+dur(s.uptime_s)+" · messages rejetés (signature) : "+s.rejected_total;
  }catch(e){$("cx").className="dot off";$("cxt").textContent="station injoignable"}
  busy=false;
}
async function act(what){await fetch("/api/"+what,{method:"POST"});refresh()}
setInterval(()=>{$("clock").textContent=hms(new Date())},1000);
setInterval(refresh,1000);refresh();
</script>
</body>
</html>)rawliteral";
