#pragma once
#include <Arduino.h>

static const char AP_PAGE[] PROGMEM = R"HTML(<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<link rel="icon" href="data:,">
<title>ESP32-S3 control panel</title>
<style>
:root{color-scheme:light;font-family:system-ui,-apple-system,sans-serif;color:#172b3a;background:#edf2f6}
*{box-sizing:border-box}body{margin:0;padding:36px 20px}main{max-width:780px;margin:auto}
.eyebrow{font-size:12px;font-weight:750;letter-spacing:.15em;color:#507286;text-transform:uppercase}
h1{font-size:clamp(28px,5vw,40px);letter-spacing:-.04em;margin:10px 0}p{line-height:1.6;color:#536979}
.badge{display:inline-block;border:1px solid #b6d7ca;background:#e3f3eb;color:#25634d;border-radius:30px;padding:6px 12px;font-size:13px}
.cards{display:grid;grid-template-columns:1fr 1fr;gap:18px;margin-top:26px}
section{background:white;border:1px solid #dbe4ea;border-radius:18px;padding:25px;box-shadow:0 6px 24px #152a3e08}
h2{font-size:18px;margin:0 0 8px}.value{font-size:42px;font-weight:750;letter-spacing:-.04em;margin:20px 0}
.value.on{color:#137559}.muted{font-size:13px;color:#617686}.buttons{display:flex;gap:10px;flex-wrap:wrap}
button{font:inherit;font-weight:650;border:0;border-radius:10px;padding:12px 18px;background:#173d56;color:white;cursor:pointer}
button.secondary{background:#eaf0f5;color:#28475e}button:hover{filter:brightness(1.12)}button:focus-visible{outline:3px solid #54adcf;outline-offset:3px}button:disabled{opacity:.5;cursor:wait}
#message{min-height:26px;margin-top:20px}footer{margin-top:24px;font-size:12px;color:#617686}
@media(max-width:580px){body{padding:24px 16px}.cards{grid-template-columns:1fr}section{padding:22px}}
</style>
</head>
<body><main>
<div class="eyebrow">ESP32-S3 / Wi-Fi access point</div>
<h1>A little control, over the air.</h1>
<p>This page is served by the ESP32-S3. Change the output or try the counter;
each action is handled by the firmware.</p>
<span class="badge" id="connection">Connecting to device...</span>
<div class="cards">
<section aria-labelledby="output-heading">
<h2 id="output-heading">Demo output</h2>
<div class="muted" id="pin">Digital output</div>
<div class="value" id="output" aria-live="polite">--</div>
<button id="toggle" type="button" aria-pressed="false" disabled>Turn output on</button>
</section>
<section aria-labelledby="counter-heading">
<h2 id="counter-heading">Device counter</h2>
<div class="muted">Stored in the running firmware</div>
<div class="value" id="counter" aria-live="polite">--</div>
<div class="buttons"><button id="increment" type="button" disabled>Add one</button>
<button class="secondary" id="reset" type="button" disabled>Reset counter</button></div>
</section>
</div>
<p id="message" role="status" aria-live="polite">Reading device state...</p>
<footer id="details"></footer>
<script>
let current=null, busy=false;
const byId=id=>document.getElementById(id);
const buttons=[byId('toggle'),byId('increment'),byId('reset')];
function render(state){
  current=state;
  byId('connection').textContent='Device connected';
  byId('output').textContent=state.output?'ON':'OFF';
  byId('output').classList.toggle('on',state.output);
  byId('toggle').textContent=state.output?'Turn output off':'Turn output on';
  byId('toggle').setAttribute('aria-pressed',String(state.output));
  byId('counter').textContent=state.counter;
  byId('pin').textContent='GPIO '+state.pin;
  byId('details').textContent='AP address: 192.168.4.1 | Connected stations: '+state.clients+' | Device uptime: '+Math.floor(state.uptime_ms/1000)+'s';
}
async function request(path,body){
  if(busy)return;
  busy=true;buttons.forEach(button=>button.disabled=true);
  byId('message').textContent=body?'Sending command...':'Reading device state...';
  try{
    const options={cache:'no-store'};
    if(body){options.method='POST';options.headers={'Content-Type':'application/x-www-form-urlencoded'};options.body=body;}
    const response=await fetch(path,options);
    if(!response.ok)throw new Error('HTTP '+response.status);
    render(await response.json());
    byId('message').textContent=body?'Command applied by the device.':'Ready.';
  }catch(error){
    byId('connection').textContent='Device unavailable';
    byId('message').textContent='Could not reach the device. Check the connection and try again.';
  }finally{busy=false;buttons.forEach(button=>button.disabled=!current);}
}
byId('toggle').addEventListener('click',()=>request('/api/output','value='+(current.output?'off':'on')));
byId('increment').addEventListener('click',()=>request('/api/counter','action=increment'));
byId('reset').addEventListener('click',()=>request('/api/counter','action=reset'));
request('/api/state');
setInterval(()=>{if(!busy&&!document.hidden)request('/api/state');},5000);
</script>
</main></body></html>)HTML";
