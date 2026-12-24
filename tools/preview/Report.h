#pragma once

// 直接从磁盘打开，地图引用同目录 PNG，统计和探针数据内嵌，不依赖本地 HTTP 服务。
constexpr char reportPage[] = R"HTML(<!doctype html>
<html lang="zh-CN"><meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>TerraReshape · 主世界地形预览</title>
<style>
*{box-sizing:border-box}body{margin:0;background:#f5f5ef;color:#213b36;font:14px/1.6 system-ui,"Microsoft Yahei",sans-serif;font-variant-numeric:tabular-nums}
main{max-width:1280px;margin:auto;padding:24px 3vw}header,.line,nav{display:flex;align-items:center;justify-content:space-between;gap:8px;flex-wrap:wrap}
h1,h2,p{margin:0}h1{font-size:24px}h2{font-size:16px;margin:20px 0 8px}a,small{color:#417065}
nav{justify-content:start;gap:5px;margin:18px 0 12px}button{cursor:pointer;color:inherit;background:transparent;padding:7px 12px;border-radius:7px;border:1px solid #c9d4c9;font:inherit}
button[aria-pressed=true]{background:#205a49;color:white;border-color:#205a49}button:hover{border-color:#205a49}
.grid{display:grid;grid-template-columns:minmax(0,1.65fr) minmax(330px,1fr);gap:22px}aside,article{min-width:0}
#map{position:relative;cursor:crosshair;overflow:hidden;background:#e9e5dc}img{display:block;width:100%;image-rendering:pixelated}#base{position:absolute;inset:0}
#split{position:absolute;inset:0 auto 0 50%;border-left:2px solid white;box-shadow:0 0 3px #254c36}
#compare{display:flex;gap:12px;align-items:center;padding:8px 0}#compare[hidden],[hidden]{display:none!important}input{flex:1;accent-color:#205a49}
#probe{display:block;background:#193c34;color:#fff;padding:9px 12px}#legend{display:flex;flex-wrap:wrap;gap:6px 14px;margin:8px 0}
i{display:inline-block;width:12px;height:12px;vertical-align:-1px;margin-right:5px;border-radius:2px}
p,footer{color:#546860}section{border-top:1px solid #c9d4c9;padding-top:8px;margin-top:16px}
table{width:100%;border-collapse:collapse;font-size:13px;text-align:right}td,th{padding:6px 3px;border-bottom:1px solid #dce2d9}td:first-child,th:first-child{text-align:left}
.meters{display:grid;grid-template-columns:1fr 1fr;gap:8px}.meters div{padding:11px;background:#e7ede3;border-radius:6px}.meters b{display:block;font-size:20px}
.bar{display:grid;grid-template-columns:112px 1fr 66px;align-items:center;margin:4px 0}.bar b{background:#dfe6db;height:9px}.bar em{display:block;height:100%;background:#518974}.bar span:last-child{text-align:right}
footer{margin:18px 0;border-top:1px solid #c9d4c9;padding:12px 0}
@media(max-width:850px){.grid{grid-template-columns:1fr}main{padding:14px}h1{font-size:21px}}
</style>
<main><header><div><small>TERRARESHAPE　/　主世界</small><h1>离线地形预览</h1></div><div id="meta"></div></header>
<nav id="tabs" aria-label="图层"></nav>
<div class="grid"><article>
<div id="map"><img id="layer" alt="当前图层"><img id="base" src="vanilla.png" alt="原版估算" hidden><div id="split" hidden></div></div>
<output id="probe"></output>
<label id="compare" hidden>原版估算<input type="range" min="0" max="100" value="50" aria-label="对照分界">重塑</label>
<div id="legend"></div><p id="caption"></p>
<section><div class="line"><span id="range"></span><a id="open">查看原图 ↗</a></div></section>
</article><aside>
<div class="meters" id="metrics"></div>
<h2>采样分布</h2><table><thead><tr><th>指标</th><th>最小</th><th>P05</th><th>中位</th><th>P95</th><th>最大</th><th>平均</th></tr></thead><tbody id="values"></tbody></table>
<h2>区域特征</h2><div id="points"></div>
<h2 id="barTitle"></h2><div id="bars"></div>
</aside></div>
<footer>本图为新地形估算。原版噪声、样条、平原群系和海平面填水存在近似。未模拟洞穴系统、含水层、旧区块混合、悬石清理及逐方块装饰。百分比按图内采样点计算。　<a href="stats.json">完整统计 JSON ↗</a></footer>
</main>
<script>
const $=id=>document.getElementById(id), fmt=x=>Number(x.toFixed(2)).toString(), pct=x=>fmt(x)+'%';
const names={landforms:['原版主导','丘陵','高原','高山','喀斯特','盆地','单面山','褶皱山','火山','孤丘','裂谷'],
coast:['无特殊分区','海崖','海蚀柱','峡湾','海山','火山岛','环礁','海沟','沙丘','沙嘴','海蚀平台','潮滩','裂谷洋脊','弧形沙岛','岩礁群岛','台地岛'],
water:['干地','海平面填水','高位河道','湖泊及出入口','回水'],slopeBins:['< 0.1','0.1 – 0.3','0.3 – 0.6','0.6 – 1','1 – 2','≥ 2']};
const terrainKey=['153d6e 深水','61c0c6 浅水','699a66 低地','b0bd77 丘陵','ae8a69 高地','f9f7f0 山顶'];
const sectionKey=['725a46 实体','f1f4ed 空气','259dbd 水','e7502b 原版地表','31925c 重塑地表'];
const layers=[
['terrain','重塑地形','北向朝上，西北光照。移到地图上可读取对应方块列。',terrainKey],
['terrain','滑动对照','拖动滑块，比较同一坐标的原版估算与重塑地形。',terrainKey],
['vanilla','原版估算','使用相同的种子、噪声和密度网格，不应用模组塑形。',terrainKey],
['elevation','地表高度','最高固体方块 Y，包含河床和湖底。色带固定，不加光照。',['14375f ≤ −24','5fb1be 62','699a66 63','b0bd77 100','ae8a69 160','f9f7f0 ≥ 235']],
['delta','高差','重塑地表减原版地表，单位为格。',['2b5ca7 ≤ −64','f5f2e5 无变化','b53822 ≥ +64']],
['landforms','地貌','按混合权重最大的地貌分类，原版主导区包含海域。','landforms'],
['coast','海岸','海岸与海底分区的主导风格，分区内不一定处处出现对应形状。','coast'],
['water','水体','海平面填水包含低洼地，未判定是否与海洋连通。','water'],
['depth','水深','水面方块 Y 减河床或海床 Y。',['eae6db 干地','61c0c6 浅水','153d6e ≥ 36 格']],
['rivers','河网','河谷和河槽的塑形影响权重，实际估计有水的范围见水体图。',['f3efe0 0','005e85 1']],
['slope','坡度','每水平一格的高度变化，使用相邻像素的固体地表计算。','slopeBins'],
['surface','地表覆盖','装饰探针权重混色，灰色表示三项均弱。',['737775 弱','36974a 灌草','e3c387 裸地','bb4e2b 落石']],
['section-x','东西剖面','经过中心 Z，从西到东。每行一格，每 32 格一条横线。',sectionKey],
['section-z','南北剖面','经过中心 X，从北到南。每行一格，每 32 格一条横线。',sectionKey]];
function show(s,palette,data){
const n=s.size,mid=Math.floor(n/2),[cx,cz]=s.center,step=s.step,slider=$('compare').querySelector('input');
$('meta').textContent='种子 '+s.signedSeed+'　中心 ('+cx+', '+cz+')　'+n+' × '+n+'　每像素 '+step+' 格';
const metric=(title,v)=>'<div>'+title+'<b>'+v+'</b></div>';
$('metrics').innerHTML=metric('固体地表 Y',s.heightY.min+' ～ '+s.heightY.max)+metric('平均绝对高差',fmt(s.meanAbsoluteDelta)+' 格')+
metric('水域占比',pct(100-s.water.dry.percent))+metric('160 格内高差 ≥ 40 格',s.relief160.tested?pct(s.relief160.passPercent):'无完整样本');
for(const [title,k] of [['地表','heightY'],['原版','vanillaY'],['高差','deltaY'],['坡度','slope'],['水深','waterDepth'],['水面','waterY']]){
 $('values').innerHTML+='<tr><td>'+title+'</td>'+['min','p05','p50','p95','max','mean'].map(p=>'<td>'+(s[k]?fmt(s[k][p]):'—')+'</td>').join('')+'</tr>';
}
for(const [title,p] of [['最高点',s.highest],['最低点',s.lowest],['最大绝对高差',s.largestChange]]){
 $('points').innerHTML+='<div class="line"><span>'+title+'</span><span>X '+p.x+'　Z '+p.z+'　Y '+p.groundY+'　Δ '+(p.deltaY>0?'+':'')+p.deltaY+'</span></div>';
}
function split(){ $('base').style.clipPath='inset(0 '+(100-slider.value)+'% 0 0)';$('split').style.left=slider.value+'%'; }
slider.oninput=split;
let active;
function probe(u,v){
 const x=active===13?mid:Math.floor(u*n),z=active===12?mid:Math.floor((active===13?u:v)*n);
 const a='ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_';
 let bits=0;
 for(let i=0;i<5;i++) bits=bits*64+a.indexOf(data[5*(z*n+x)+i]);
 const ground=(bits&511)-64,orig=((bits>>9)&511)-64,depth=(bits>>18)&511;
 $('probe').textContent='X '+(cx+(x-mid)*step)+'　Z '+(cz+(z-mid)*step)+(active>=12?'　Y '+(s.topY-Math.floor(v*s.levels)):'')+
 '　地表 '+ground+'　原版 '+orig+'　Δ '+(ground-orig)+'　'+names.water[bits>>27]+(depth?'　水面 '+(ground+depth)+'　水深 '+depth:'');
}
$('map').onpointermove=e=>{
 const b=$('map').getBoundingClientRect(),unit=x=>Math.min(0.999999,Math.max(0,x));
 probe(unit((e.clientX-b.left)/b.width),unit((e.clientY-b.top)/b.height));
};
function select(i){
 active=i;
 const [file,title,caption,key]=layers[i];
 for(const [j,b] of [...$('tabs').children].entries()) b.setAttribute('aria-pressed',i===j);
 $('layer').src=$('open').href=file+'.png';$('layer').alt=title;
 for(const el of ['compare','base','split']) $(el).hidden=i!==1;
 split(); $('caption').textContent=caption;
 $('range').textContent=i>=12?'顶部 Y '+s.topY+'　底部 Y −64　水平每像素 '+step+' 格':'西北 ('+s.firstXZ.join(', ')+')　东南 ('+s.lastXZ.join(', ')+')';
 const colors=k=>names[k].map((name,j)=>palette[k][j].toString(16).padStart(6,'0')+' '+name);
 $('legend').innerHTML=(typeof key==='string'?colors(key):key).map(t=>'<span><i style="background:#'+t.slice(0,6)+'"></i>'+t.slice(7)+'</span>').join('');
 const k=typeof key==='string'?key:(file==='rivers'||file==='depth'?'water':file==='delta'?'change':'heightBands');
 $('barTitle').textContent=({water:'水体',heightBands:'重塑地表高度',coast:'海岸分区',landforms:'主导地貌',slopeBins:'坡度',change:'高度变化'})[k]+'占比';
 $('bars').innerHTML=Object.values(s[k]).map((v,j)=>{
  const text=k==='heightBands'?v.fromY+' ～ '+v.toY:k==='change'?['下切','不变','抬升'][j]:names[k][j];
  const color=palette[k]?'#'+palette[k][j].toString(16).padStart(6,'0'):'#518974';
  return '<div class="bar" title="'+v.count+' 个采样点"><span>'+text+'</span><b><em style="background:'+color+';width:'+v.percent+'%"></em></b><span>'+pct(v.percent)+'</span></div>';
 }).join('');
 probe((mid+0.5)/n,(mid+0.5)/n);
}
layers.forEach((layer,i)=>{const b=document.createElement('button');b.textContent=layer[1];b.onclick=()=>select(i);$('tabs').append(b)});
select(0);
}
)HTML";
