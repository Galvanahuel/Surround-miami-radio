// Menu web embebido de radio-surround.
//
// Se sirve desde el propio payload: entras con el navegador del celular o la PC
// a http://IP_DE_LA_PS5:8080 y cambias modo, ganancias y orden de canales en vivo.
//
// Separado en su propio header para que main.c no quede ilegible.

#ifndef RS_HTTP_H
#define RS_HTTP_H

static const char RS_PAGE[] =
"<!DOCTYPE html><html lang=es><head><meta charset=utf-8>"
"<meta name=viewport content='width=device-width,initial-scale=1'>"
"<title>radio-surround</title><style>"
"*{box-sizing:border-box}"
"body{margin:0;padding:16px;font:15px system-ui,sans-serif;background:#13151a;color:#e6e8ec}"
"h1{font-size:18px;margin:0 0 4px}"
"p.sub{margin:0 0 18px;color:#8b93a1;font-size:13px}"
"fieldset{border:1px solid #2a2f3a;border-radius:10px;margin:0 0 16px;padding:14px}"
"legend{padding:0 6px;color:#9aa3b2;font-size:12px;text-transform:uppercase;letter-spacing:.06em}"
".modes{display:flex;gap:8px;flex-wrap:wrap}"
".modes button{flex:1;min-width:84px}"
"button{background:#222733;color:#e6e8ec;border:1px solid #333a49;border-radius:8px;"
"padding:10px 12px;font:inherit;cursor:pointer}"
"button:hover{background:#2b3140}"
"button.on{background:#2f6df0;border-color:#2f6df0;color:#fff}"
".row{display:flex;align-items:center;gap:10px;margin:9px 0}"
".row label{flex:0 0 120px;color:#aeb6c4;font-size:13px}"
".row input[type=range]{flex:1}"
".row .val{flex:0 0 52px;text-align:right;font-variant-numeric:tabular-nums;color:#8b93a1}"
".chgrid{display:grid;grid-template-columns:repeat(4,1fr);gap:8px}"
".chgrid button{padding:14px 4px;font-size:13px}"
".map{display:grid;grid-template-columns:repeat(2,1fr);gap:8px}"
".map div{display:flex;align-items:center;gap:8px}"
".map span{flex:0 0 92px;color:#aeb6c4;font-size:12px}"
".map select{flex:1;background:#222733;color:#e6e8ec;border:1px solid #333a49;"
"border-radius:6px;padding:7px}"
"#st{color:#8b93a1;font-size:12px;line-height:1.7;white-space:pre-wrap}"
".warn{background:#2a1f12;border:1px solid #5a3d16;color:#e8c893;padding:10px;"
"border-radius:8px;font-size:13px;margin:0 0 14px}"
"</style></head><body>"

"<h1>radio-surround</h1>"
"<p class=sub>Menu en vivo. Los cambios se aplican al instante.</p>"
"<div class=warn id=w style=display:none></div>"

"<fieldset><legend>Modo</legend><div class=modes>"
"<button id=m_probe onclick=\"setMode('probe')\">Sonda</button>"
"<button id=m_wav   onclick=\"setMode('wav')\">WAV propios</button>"
"<button id=m_game  onclick=\"setMode('game')\">Radio del juego</button>"
"<button id=m_idle  onclick=\"setMode('idle')\">Silencio</button>"
"</div></fieldset>"

"<fieldset><legend>Identificar parlantes</legend>"
"<p class=sub style=\"margin:0 0 10px\">Toca un canal y escucha de que parlante sale. "
"Volve a tocarlo para cortar el tono.</p>"
"<div class=chgrid id=chg></div></fieldset>"

"<fieldset><legend>Orden de canales</legend>"
"<p class=sub style=\"margin:0 0 10px\">Asigna cada canal logico al indice fisico "
"que escuchaste.</p>"
"<div class=map id=mapg></div></fieldset>"

"<fieldset><legend>Mezcla</legend><div id=sliders></div></fieldset>"

"<fieldset><legend>Estado</legend><div id=st>cargando...</div>"
"<div style=\"margin-top:12px;display:flex;gap:8px;flex-wrap:wrap\">"
"<button onclick=save()>Guardar en surround.txt</button>"
"<button id=q onclick=quit()>Cerrar el mod</button></div>"
"<p class=sub style=\"margin:10px 0 0\">Cerra el mod antes de cargar una version "
"nueva: suspender la consola o sacar el USB no lo mata.</p>"
"</fieldset>"

"<script>"
"var LOG=['FL','FR','CENTRO','LFE','TRAS IZQ','TRAS DER','LAT IZQ','LAT DER'];"
"var SL=[['g_front','Frontales',0,2,0.05],['g_center','Centro',0,2,0.05],"
"['g_lfe','LFE',0,2,0.05],['g_rear_mid','Traseros mid',0,2,0.05],"
"['g_rear_side','Traseros side',0,2,0.05],['g_side','Laterales',0,2,0.05],"
"['rear_ms','Retardo (ms)',0,60,1],['master','Master',0,1.2,0.05],"
"['tone_hz','Tono (Hz)',110,2000,10]];"
"var tone=-1,S={};"

"function api(p){return fetch(p).then(function(r){return r.json()}).catch(function(){return null})}"
"function setMode(m){api('/api/set?mode='+m).then(refresh)}"
"function save(){api('/api/save').then(function(){flash('Guardado en surround.txt')})}"
"function quit(){if(!confirm('Cerrar el mod? Se corta el audio y el menu deja de responder.'))return;"
"api('/api/quit');flash('Cerrado. Ya podes cargar otro .elf.');"
"setTimeout(function(){document.getElementById('st').textContent='el mod se cerro.'},600)}"
"function flash(t){var w=document.getElementById('w');w.textContent=t;"
"w.style.display='block';setTimeout(function(){w.style.display='none'},2500)}"

"function playTone(c){tone=(tone===c)?-1:c;api('/api/tone?ch='+tone).then(refresh)}"

"function buildCh(){var g=document.getElementById('chg');g.innerHTML='';"
"for(var i=0;i<8;i++){(function(i){var b=document.createElement('button');"
"b.id='ch'+i;b.textContent='Canal '+i;b.onclick=function(){playTone(i)};"
"g.appendChild(b)})(i)}}"

"function buildMap(){var g=document.getElementById('mapg');g.innerHTML='';"
"for(var i=0;i<8;i++){(function(i){var d=document.createElement('div');"
"var s=document.createElement('span');s.textContent=LOG[i];"
"var sel=document.createElement('select');"
"for(var k=-1;k<8;k++){var o=document.createElement('option');o.value=k;"
"o.textContent=(k<0?'apagado':'fisico '+k);sel.appendChild(o)}"
"sel.id='map'+i;sel.onchange=function(){var v=[];"
"for(var j=0;j<8;j++)v.push(document.getElementById('map'+j).value);"
"api('/api/set?map='+v.join(','))};"
"d.appendChild(s);d.appendChild(sel);g.appendChild(d)})(i)}}"

"function buildSliders(){var g=document.getElementById('sliders');g.innerHTML='';"
"SL.forEach(function(s){var d=document.createElement('div');d.className='row';"
"var l=document.createElement('label');l.textContent=s[1];"
"var r=document.createElement('input');r.type='range';r.min=s[2];r.max=s[3];"
"r.step=s[4];r.id='s_'+s[0];"
"var v=document.createElement('span');v.className='val';v.id='v_'+s[0];"
"r.oninput=function(){v.textContent=r.value;api('/api/set?'+s[0]+'='+r.value)};"
"d.appendChild(l);d.appendChild(r);d.appendChild(v);g.appendChild(d)})}"

"function refresh(){api('/api/state').then(function(s){if(!s)return;S=s;"
"['probe','wav','game','idle'].forEach(function(m){"
"var b=document.getElementById('m_'+m);if(b)b.className=(s.mode===m)?'on':''});"
"for(var i=0;i<8;i++){var b=document.getElementById('ch'+i);"
"if(b)b.className=(s.tone_ch===i)?'on':'';"
"var sel=document.getElementById('map'+i);"
"if(sel&&document.activeElement!==sel)sel.value=s.map[i]}"
"SL.forEach(function(x){var r=document.getElementById('s_'+x[0]);"
"var v=document.getElementById('v_'+x[0]);"
"if(r&&document.activeElement!==r){r.value=s[x[0]];v.textContent=s[x[0]]}});"
"document.getElementById('st').textContent="
"'build: '+s.build+'\\n'+"
"'puerto de audio: '+s.port+'  ('+s.nch+' canales)\\n'+"
"'bloques enviados: '+s.blocks+'\\n'+"
"'fuente: '+s.src+'\\n'+"
"'pico L/R: '+s.peak_l+' / '+s.peak_r+'\\n'+"
"'abrir: '+rc(s.open_rc)+'   volumen: '+rc(s.vol_rc)+'   HDMI 6ch: '+rc(s.cfg_rc)+'\\n'+"
"'salida: '+rc(s.out_rc)+'   bloques fallados: '+s.out_err})}"

"function rc(v){if(v===2147483647)return'no intentado';if(v<0)return'ERROR '+(v>>>0).toString(16);return'ok ('+v+')'}"

"buildCh();buildMap();buildSliders();refresh();setInterval(refresh,700);"
"</script></body></html>";

#endif
