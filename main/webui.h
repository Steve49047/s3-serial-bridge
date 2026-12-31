#pragma once

// 内嵌网页（单文件，无外部依赖）
static const char WEBUI_HTML[] =
R"rawliteral(<!DOCTYPE html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>ESP32-S3 串口桥</title>
<style>
*{box-sizing:border-box}
body{margin:0;background:#0e1116;color:#cfd8e3;font:14px/1.5 -apple-system,BlinkMacSystemFont,"Segoe UI",Roboto,"Helvetica Neue",Arial,"PingFang SC","Microsoft YaHei",sans-serif}
header{padding:10px 12px;background:#151a21;border-bottom:1px solid #232b36;display:flex;flex-wrap:wrap;gap:8px;align-items:center;justify-content:space-between}
h1{font-size:15px;margin:0;font-weight:600;color:#e6edf6}
.stat{font-size:12px;color:#8b98a9}
.stat b{color:#7ee787;font-weight:600}
.panel{padding:10px 12px;border-bottom:1px solid #232b36;display:flex;flex-wrap:wrap;gap:8px;align-items:center;background:#11161d}
label{font-size:12px;color:#8b98a9}
input,select,button{background:#1b222c;color:#dbe6f3;border:1px solid #2c3744;border-radius:6px;padding:6px 8px;font-size:13px;font-family:inherit}
input:focus,select:focus{outline:none;border-color:#3b82f6}
button{cursor:pointer}
button:hover{background:#243040}
button.primary{background:#1f6feb;border-color:#1f6feb;color:#fff}
button.primary:hover{background:#2b7cf5}
#term{margin:0;padding:10px 12px;height:calc(100vh - 210px);min-height:220px;overflow:auto;background:#0a0d11;color:#c9d1d9;font:13px/1.45 ui-monospace,SFMono-Regular,Menlo,Consolas,"Courier New",monospace;white-space:pre-wrap;word-break:break-all}
#term .sys{color:#6e7681}
.sendbar{position:fixed;left:0;right:0;bottom:0;padding:8px 10px;background:#151a21;border-top:1px solid #232b36;display:flex;gap:6px;align-items:center}
.sendbar input[type=text]{flex:1;min-width:60px}
.dot{display:inline-block;width:8px;height:8px;border-radius:50%;background:#f85149;margin-right:5px;vertical-align:middle}
.dot.on{background:#3fb950}
</style>
</head>
<body>
<header>
  <h1>ESP32-S3 串口桥</h1>
  <div class="stat" id="stat"><span class="dot" id="dot"></span><span id="statText">连接中…</span></div>
</header>

<div class="panel">
  <label>波特率</label>
  <input id="baud" type="number" style="width:100px" value="115200" min="50" max="4000000">
  <button class="primary" onclick="applyBaud()">设置</button>
  <select id="baudPreset" onchange="pickBaud(this.value)">
    <option value="">常用…</option>
    <option>1200</option><option>2400</option><option>4800</option><option>9600</option>
    <option>19200</option><option>38400</option><option>57600</option><option>115200</option>
    <option>230400</option><option>460800</option><option>921600</option><option>1500000</option>
  </select>
  <label>数据/校验/停止</label>
  <select id="db" onchange="applyFormat()"><option>8</option><option>7</option><option>6</option><option>5</option></select>
  <select id="par" onchange="applyFormat()"><option>N</option><option>E</option><option>O</option></select>
  <select id="sb" onchange="applyFormat()"><option>1</option><option>2</option></select>
  <button onclick="toggleHex()" id="hexBtn">显示: 文本</button>
  <button onclick="clearBuf()">清屏</button>
  <a href="/help" target="_blank" style="margin-left:auto;color:#58a6ff;text-decoration:none;font-size:13px">技术文档 /help</a>
</div>

<pre id="term"></pre>

<div class="sendbar">
  <input id="tx" type="text" placeholder="输入要发给串口的内容，回车发送（支持 \n 转义）">
  <select id="eol" title="行尾">
    <option value="">无</option>
    <option value="\n" selected>LF</option>
    <option value="\r">CR</option>
    <option value="\r\n">CRLF</option>
  </select>
  <button class="primary" onclick="doSend()">发送</button>
</div>

<script>
var seq = 0, hexMode = false, hooking = false;
var term = document.getElementById('term');

function log(line){
  var d = document.createElement('span');
  d.className = 'sys'; d.textContent = line + '\n';
  term.appendChild(d); term.scrollTop = term.scrollHeight;
}

function unescape(s){
  return s.replace(/\\r/g,'\r').replace(/\\n/g,'\n').replace(/\\t/g,'\t').replace(/\\\\/g,'\\');
}

function append(bytes){
  if(!bytes.length) return;
  var txt;
  if(hexMode){
    var a=[]; for(var i=0;i<bytes.length;i++){ var h=bytes[i].toString(16); a.push(h.length<2?'0'+h:h); }
    txt = a.join(' ') + ' ';
  } else {
    txt = new TextDecoder('utf-8',{fatal:false}).decode(bytes);
  }
  term.appendChild(document.createTextNode(txt));
  if(term.textContent.length > 200000) term.textContent = term.textContent.slice(-120000);
  term.scrollTop = term.scrollHeight;
}

async function poll(){
  try{
    var r = await fetch('/api/rx?fmt=raw&max=8192&since='+seq);
    var next = r.headers.get('X-Seq-Next');
    var lost = r.headers.get('X-Lost');
    if(lost && lost !== '0') log('[缓冲溢出，丢了 '+lost+' 字节]');
    var ab = await r.arrayBuffer();
    if(next !== null) seq = parseInt(next, 10);
    append(new Uint8Array(ab));
  }catch(e){}
  setTimeout(poll, 120);
}

function status(){
  fetch('/api/status').then(function(r){return r.json();}).then(function(j){
    var u = j.uart;
    document.getElementById('baud').value = u.baud;
    document.getElementById('db').value = u.data;
    document.getElementById('par').value = u.parity;
    document.getElementById('sb').value = u.stop;
    document.getElementById('dot').className = 'dot' + (j.wifi.connected ? ' on' : '');
    document.getElementById('statText').textContent =
      (j.wifi.connected ? j.wifi.ip : 'WiFi 未连接 / AP '+j.wifi.ap) + ' (' + j.mdns + ') ' +
      ' · ' + u.baud + ' ' + u.data + u.parity + u.stop +
      ' · RX ' + j.rx_total + ' B · TX ' + j.tx_total + ' B' +
      ' · 过滤 ' + (j.filter.enabled ? (j.filter.mode === 'include' ? '只留' : '屏蔽') + j.filter.rules + '条' : '关');
  }).catch(function(){});
}

function applyBaud(){
  var v = document.getElementById('baud').value;
  fetch('/api/baud?value='+encodeURIComponent(v)).then(function(r){return r.json();}).then(function(j){
    if(j.ok){ log('[波特率 = '+j.baud+']'); } else { log('[设置失败: '+j.error+']'); }
    status();
  });
}
function pickBaud(v){ if(!v) return; document.getElementById('baud').value = v; applyBaud(); }
function applyFormat(){
  var q = 'data='+document.getElementById('db').value
        + '&parity='+document.getElementById('par').value
        + '&stop='+document.getElementById('sb').value;
  fetch('/api/format?'+q).then(function(r){return r.json();}).then(function(j){
    log(j.ok ? '[格式 '+j.data+j.parity+j.stop+']' : '[格式设置失败]');
  });
}
function toggleHex(){
  hexMode = !hexMode;
  document.getElementById('hexBtn').textContent = '显示: ' + (hexMode ? 'HEX' : '文本');
}
function clearBuf(){
  fetch('/api/clear').then(function(r){return r.json();}).then(function(j){
    seq = j.next; term.textContent = ''; log('[已清空]');
  });
}
function doSend(){
  var el = document.getElementById('tx');
  var s = el.value;
  if(!s) return;
  var body = unescape(s) + unescape(document.getElementById('eol').value);
  fetch('/api/tx?text='+encodeURIComponent(body)).then(function(r){return r.json();})
    .then(function(j){ if(!j.ok) log('[发送失败]'); });
  el.value = '';
}
document.getElementById('tx').addEventListener('keydown', function(e){
  if(e.key === 'Enter'){ e.preventDefault(); doSend(); }
});
status(); poll(); setInterval(status, 3000);
</script>
</body>
</html>)rawliteral";
