// Simula el DOM y el /api del payload para probar la logica del menu.
const els = {}, calls = [];
function mk(tag){
  return { tagName:tag, children:[], style:{}, _id:'',
    set id(v){ this._id=v; els[v]=this; }, get id(){ return this._id; },
    textContent:'', className:'', value:'', innerHTML:'',
    appendChild(c){ this.children.push(c); } };
}
global.document = {
  getElementById:(id)=>els[id]||null,
  createElement:mk,
  activeElement:null
};
const realST = setTimeout;
global.setTimeout=(f)=>f(); global.setInterval=()=>{};

let state = { mode:'wav', map:[0,1,2,3,4,5,6,7], g_front:1, g_center:0, g_lfe:0,
  g_rear_mid:0.5, g_rear_side:0.45, g_side:0, master:0.9, rear_ms:18,
  tone_hz:440, tone_ch:-1, port:3, nch:8, blocks:1234, src:'wav: x.wav',
  peak_l:0.5, peak_r:0.4 };

global.fetch = (p) => { calls.push(p);
  return Promise.resolve({ json:()=>Promise.resolve(p.includes('/api/state')?state:{ok:1}) }); };

// contenedores que la pagina espera
['chg','mapg','sliders','st','w','m_probe','m_wav','m_game','m_idle'].forEach(id=>{
  const e = mk('div'); e.id = id;
});

require('./page.js');

(async()=>{
  for(let i=0;i<20;i++) await Promise.resolve();

  const r=[];
  r.push(['botones de canal', els['chg'].children.length===8]);
  r.push(['selects de mapeo',  els['mapg'].children.length===8]);
  r.push(['sliders',           els['sliders'].children.length===9]);
  const sel0 = els['map0'];
  r.push(['opciones por select (-1..7)', sel0 && sel0.children.length===9]);
  r.push(['modo activo marcado', els['m_wav'].className==='on' && els['m_probe'].className==='']);
  r.push(['slider refleja estado', els['s_g_rear_mid'].value===0.5]);
  r.push(['estado renderizado', els['st'].textContent.includes('8 canales')]);
  r.push(['pidio /api/state', calls.some(c=>c.includes('/api/state'))]);

  // simular click en canal 3
  els['chg'].children[3].onclick();
  r.push(['tono dispara /api/tone?ch=3', calls.some(c=>c==='/api/tone?ch=3')]);
  // y de nuevo -> apaga
  state.tone_ch=3;
  els['chg'].children[3].onclick();
  r.push(['segundo toque apaga (ch=-1)', calls.some(c=>c==='/api/tone?ch=-1')]);

  // cambiar mapeo
  els['map4'].value=5;
  els['mapg'].children[4].children[1].onchange();
  r.push(['mapeo manda los 8 indices', calls.some(c=>c.startsWith('/api/set?map=')&&c.split('=')[1].split(',').length===8)]);

  // mover un slider
  els['s_master'].value=0.75;
  els['sliders'].children[7].children[1].oninput();
  r.push(['slider manda /api/set', calls.some(c=>c==='/api/set?master=0.75')]);

  let bad=0;
  for(const [n,ok] of r){ if(!ok) bad++; console.log((ok?'  OK   ':'  FALLA')+'  '+n); }
  console.log(bad? `\n${bad} fallas` : '\nTodo OK');
  process.exit(bad?1:0);
})();
