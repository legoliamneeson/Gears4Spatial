"""Create a local CSV and interactive report from Gears 4 summary counters."""
import csv
import json
from pathlib import Path
import sys

CHANNELS = 'FL FR FC LFE BL BR SL SR TFL TFR TBL TBR'.split()
LOWER = [c for c in CHANNELS[:8] if c != 'LFE']
PAIRS = [h+'_'+b for h in CHANNELS[8:] for b in LOWER]
FIELDS = ['start_s','received_frames','startup_frames','missing_frames','short_blocks',
          'overflow_frames','mean_queue_ms','max_queue_ms','nonfinite_samples']
FIELDS += [c+'_rms_dbfs' for c in CHANNELS] + [c+'_peak_dbfs' for c in CHANNELS] + PAIRS


def decode(raw):
    if len(raw)!=60:
        raise ValueError('Unexpected audio window format')
    index, received, startup, events, overflow, mean, peak, invalid = raw[:8]
    return [index/4, received, startup, 12000-received-startup, events, overflow,
            round(mean/48,3),round(peak/48,3),invalid,
            *(x/10 for x in raw[8:32]),*(None if x is None else x/1000 for x in raw[32:])]


def write_report(path):
    path = Path(path)
    rows = []
    dropped = 0
    with path.open(encoding='utf-8') as stream:
        for line in stream:
            try:
                status = json.loads(line).get('status') or {}
            except json.JSONDecodeError:
                continue  # A session interrupted during its last write.
            dropped = max(dropped,status.get('diagnostic_drops',0))
            rows.extend(decode(raw) for raw in status.get('audio_windows',[]))
    if not rows:
        return None
    with path.with_suffix('.csv').open('w',newline='',encoding='utf-8') as stream:
        writer = csv.writer(stream)
        writer.writerow(FIELDS)
        writer.writerows(rows)
    data = json.dumps([rows,CHANNELS,LOWER,dropped],separators=(',',':'),allow_nan=False)
    html = path.with_suffix('.html')
    html.write_text(PAGE.replace('__DATA__',data.replace('<',r'\u003c')),encoding='utf-8')
    return html


PAGE = """<!doctype html><html lang="en"><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1"><title>Gears 4 · Spatial audio</title>
<style>
*{box-sizing:border-box}body{margin:0 auto;max-width:1220px;padding:3vw;background:#0d131c;color:#e7eff9;font:15px/1.5 system-ui}
h1{font-size:clamp(24px,3vw,38px);margin:0}h2{font-size:18px;margin:24px 0 6px}
p,small{color:#a9bed4}p{margin:6px 0 14px}section{background:#151f2c;border:1px solid #2a3a4a;border-radius:12px;padding:16px;margin-top:16px}
#stats{display:flex;flex-wrap:wrap;gap:12px 32px}b{font-size:21px;display:block;color:#64ddc5}
canvas,input{width:100%;accent-color:#64ddc5}canvas{height:345px;cursor:crosshair}
table{width:100%;text-align:right;border-collapse:collapse;font-size:14px;font-variant-numeric:tabular-nums}
th,td{padding:6px;border-bottom:1px solid #304052}th:first-child{text-align:left}
button,select{background:#243a4c;border:1px solid #50667a;color:white;border-radius:5px;padding:6px}
#point{font-variant-numeric:tabular-nums;color:#ffd688}section{overflow:auto}label{float:right}strong{color:#64ddc5}
</style>
<h1>Gears of War 4 · Spatial audio</h1>
<p>Wwise 7.1.4 input · 48 kHz · 250 ms windows · before mix adjustments and limiting</p>
<section id="stats"></section>
<h2>Height throughout the session</h2>
<p>Active means RMS above −60 dBFS in windows with at least 90% of frames received. Similarity shows the most frequent strongest lower-channel match by absolute correlation. It cannot identify emitters.</p>
<section id="overview"></section>
<h2>Channel activity <label><select id="mode"><option value="9">RMS</option><option value="21">Peak</option></select></label></h2>
<p>Dark below −72 dBFS · blue at −48 · teal at −24 · gold near 0. Red marks missing audio after startup. Zoomed-out pixels show the loudest window. Gray marks startup. Purple marks lost telemetry.</p>
<section><canvas id="map" aria-label="Channel level timeline"></canvas>
<input aria-label="Window" type="range" id="seek" min="0" value="0" step="1">
<button id="back">Previous gap</button> <button id="next">Next gap</button>
<p id="point"></p><div id="levels"></div></section>
<h2>Height correlation at the selected time</h2>
<p>Signed Pearson correlation at zero delay. +1 means matching waveforms, −1 means opposite polarity. A dash means insufficient signal. Low correlation alone cannot establish independent objects.</p>
<section id="matrix"></section>
<h2>How to read this session</h2>
<p>FL/FR are front, FC is center, BL/BR are back and SL/SR are side. T marks top speakers. LFE is excluded from correlation. Levels use received frames only and floor at −120 dBFS. Queue time measures buffered audio at the renderer, not full playback delay. A missing frame means no sample was ready, even if the scene was quiet. Recorded silence counts as valid input.</p>
<p>Time starts at renderer initialization. Polling can leave the last two seconds unreported. The matching CSV contains individual windows, including short blocks, queue depth, and overflow counters.</p>
<script>
const [rows,names,lower,drops]=__DATA__;
const el=id=>document.getElementById(id), seek=el('seek'), canvas=el('map');
const sum=i=>rows.reduce((a,r)=>a+r[i],0),duration=rows.at(-1)[0]+.25;
const stamp=s=>Math.floor(s/60)+':'+(s%60).toFixed(2).padStart(5,'0');
const stat=(v,t)=>'<div><b>'+v+'</b>'+t+'</div>';
el('stats').innerHTML=stat(stamp(duration),'Render time')+stat((sum(2)/48000).toFixed(2)+' s','Startup wait')+
stat((sum(3)/48).toFixed(1)+' ms','Missing after start')+stat(sum(4),'Short blocks')+
stat(sum(5),'Overflow frames')+stat(drops,'Dropped windows')+stat(sum(8),'Invalid samples');
seek.max=rows.length-1;seek.value=Math.max(0,rows.findIndex(r=>r[1]>0));
function color(db){
 const scale=['#121e2f','#193553','#245584','#237e9d','#20b5ac','#62dcc1','#fbc275'];
 return scale[Math.min(6,Math.max(0,Math.floor((db+72)/12)))];
}
function draw(){
 const width=Math.max(290,canvas.clientWidth),w=width-60,ratio=devicePixelRatio||1;
 canvas.width=width*ratio;canvas.height=345*ratio;const g=canvas.getContext('2d');g.scale(ratio,ratio);
 g.font='12px system-ui';g.fillStyle='#5a4078';g.fillRect(48,4,w,308);
 const bins=[],offset=Number(el('mode').value);
 for(const r of rows){
  const x=Math.floor(r[0]*w/duration);
  if(!bins[x])bins[x]=[...r];else{
   const b=bins[x];b[3]+=r[3];b[1]+=r[1];
   for(let i=0;i<12;i++)b[offset+i]=Math.max(b[offset+i],r[offset+i]);
  }
 }
 bins.forEach((r,x)=>{
  let dx=Math.max(1,Math.ceil(.25*w/duration));
  for(let c=0;c<12;c++){g.fillStyle=r[1]?color(r[offset+c]):'#465264';g.fillRect(48+x,4+c*23+(c>=8?5:0),dx,21)}
  g.fillStyle=r[3]?'#ff6976':r[1]?'#203346':'#465264';g.fillRect(48+x,289,dx,22);
 });
 g.fillStyle='#c9daec';names.forEach((n,c)=>g.fillText(n,5,19+c*23+(c>=8?5:0)));g.fillText('Gap',5,304);
 const ticks=Math.max(2,Math.floor(w/110));for(let i=0;i<ticks;i++)g.fillText(stamp(duration*i/ticks),48+i*w/ticks,333);
 g.fillStyle='#fff';g.fillRect(48+rows[+seek.value][0]*w/duration,3,1.5,310);
}
const cells=items=>items.map(x=>'<td>'+x+'</td>').join('');
const valid=rows.filter(r=>r[1]>=10800);
el('overview').innerHTML='<table><tr><th>Speaker</th><th>Active time</th><th>Peak dBFS</th><th>Most frequent match</th><th>Strong match |r| ≥ 0.8</th></tr>'+names.slice(8).map((name,i)=>{
 const active=valid.filter(r=>r[17+i]>-60);
 let counts=lower.map(()=>0),strong=0,matched=0;
 for(const r of active){
  let best=-1;
  for(let k=0;k<7;k++){
   const v=r[33+i*7+k];
   if(v!==null&&(best<0||Math.abs(v)>Math.abs(r[33+i*7+best])))best=k;
  }
  if(best>=0){counts[best]++;matched++;if(Math.abs(r[33+i*7+best])>=.8)strong++}
 }
 const peak=valid.reduce((m,r)=>Math.max(m,r[29+i]),-120);
 const pct=(a,b)=>b?(100*a/b).toFixed(1)+'%':'—';
 return '<tr><th>'+name+'</th>'+cells([pct(active.length,valid.length),valid.length?peak.toFixed(1):'—',matched?lower[counts.indexOf(Math.max(...counts))]:'—',pct(strong,matched)])+'</tr>';
}).join('')+'</table>';
function show(){
 const r=rows[Number(seek.value)];draw();
 el('point').textContent=stamp(r[0])+' · '+r[1]+' received frames · '+(r[3]/48).toFixed(2)+' ms missing · '+r[6]+' / '+r[7]+' ms mean / max queue · '+r[5]+' overflow frames';
 el('levels').innerHTML='<table><tr><th>dBFS</th>'+cells(names)+'</tr>'+['RMS','Peak'].map((n,i)=>'<tr><th>'+n+'</th>'+cells(r.slice(9+i*12,21+i*12).map(x=>r[1]?x.toFixed(1):'—'))+'</tr>').join('')+'</table>';
 el('matrix').innerHTML='<table><tr><th>Height</th>'+cells(lower)+'</tr>'+names.slice(8).map((n,i)=>'<tr><th>'+n+'</th>'+r.slice(33+7*i,40+7*i).map(v=>'<td style="background:rgba('+(v<0?'239,124,92,':'36,178,166,')+Math.abs(v)*.7+')">'+(v===null?'—':v.toFixed(2))+'</td>').join('')+'</tr>').join('')+'</table>';
}
function gap(delta){
 for(let i=1;i<=rows.length;i++){let j=(+seek.value+delta*i+rows.length)%rows.length;if(rows[j][3]){seek.value=j;show();break}}
}
canvas.onclick=e=>{const t=(e.offsetX-48)*duration/(Math.max(290,canvas.clientWidth)-60);let i=rows.findIndex(r=>r[0]+.25>t);seek.value=i<0?rows.length-1:i;show()};
el('back').onclick=()=>gap(-1);el('next').onclick=()=>gap(1);seek.oninput=show;el('mode').onchange=draw;window.onresize=draw;show();
</script></html>"""


if __name__ == '__main__':
    arguments = sys.argv[1:]
    if not arguments:
        logs = Path(__file__).resolve().parent / 'gears4-spatial-logs'
        arguments = sorted(logs.glob('*.jsonl'),reverse=True)
    for argument in arguments:
        result = write_report(argument)
        if result:
            print(result)
            if not sys.argv[1:]:
                import os
                os.startfile(result)
                break
    else:
        if not sys.argv[1:]:
            print('No diagnostic windows yet. Enable Diagnostics=1 and play a campaign session first.')
