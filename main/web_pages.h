#pragma once
static const char *CSS =
"<style>"
"body{font-family:sans-serif;max-width:600px;margin:40px auto;padding:0 16px;background:#f5f5f5;color:#333;}"
".card{background:#fff;padding:24px;border-radius:12px;box-shadow:0 2px 8px rgba(0,0,0,0.1);margin-bottom:20px}"
".wifi-item{padding:12px;border-bottom:1px solid #eee;cursor:pointer;display:flex;justify-content:space-between;align-items:center}"
".wifi-item:hover{background:#f0f8ff}"
"textarea,input[type=text]{width:100%;padding:8px;margin:8px 0;border:1px solid #ccc;border-radius:6px;box-sizing:border-box;font-family:monospace;}"
"button{padding:10px 24px;font-size:16px;background:#007aff;color:#fff;border:none;border-radius:6px;cursor:pointer}"
"</style>";

static const char *PAGE_CMD =
"<!DOCTYPE html><html><head><meta charset='utf-8'><meta name='viewport' content='width=device-width,initial-scale=1'><title>USB 命令配置</title>%s</head>"
"<body><h2>USB 命令配置</h2>"
"<div class='card'><h3>当前命令:</h3>"
"<div style='background:#eee;padding:12px;border-radius:6px;margin-bottom:12px;word-break:break-all;'>%s</div>"
"<form method='POST' action='/save_cmd'>"
"<textarea name='cmd' rows='4' placeholder='输入命令 (无需 adb shell 前缀)'>%s</textarea>"
"<button type='submit'>保存命令</button></form></div></body></html>";

static const char *PAGE_WIFI =
"<!DOCTYPE html><html><head><meta charset='utf-8'><meta name='viewport' content='width=device-width,initial-scale=1'><title>WiFi 配置</title>%s</head>"
"<body><h2>WiFi 配置</h2>"
"<div class='card'><h3>当前保存: %s</h3>"
"<div id='list'><p>正在扫描附近 WiFi...</p></div></div>"
"<script>"
"const form=document.createElement('form');form.method='POST';form.action='/save_wifi';document.body.appendChild(form);"
"const si=document.createElement('input');si.type='hidden';si.name='ssid';form.appendChild(si);"
"const pi=document.createElement('input');pi.type='hidden';pi.name='pass';form.appendChild(pi);"
"fetch('/scan').then(r=>r.json()).then(data=>{"
"const list=document.getElementById('list');list.innerHTML='';"
"if(!data||data.length===0){list.innerHTML='<p>未发现 WiFi</p>';return;}"
"data.forEach(item=>{"
"if(!item.ssid)return;"
"const div=document.createElement('div');div.className='wifi-item';"
"div.innerHTML='<span>'+item.ssid+(item.auth!==0?' 🔒':'')+'</span><span>'+item.rssi+' dBm</span>';"
"div.onclick=()=>{const p=prompt('密码:');if(p!==null){si.value=item.ssid;pi.value=p;form.submit();}};"
"list.appendChild(div);});"
"});</script></body></html>";

static const char *PAGE_FALLBACK =
"<!DOCTYPE html><html><head><meta charset='utf-8'><title>ESP32</title>%s</head>"
"<body><h2>ESP32 运行中</h2><div class='card'><p>当前状态无法提供此服务，请检查开发板屏幕。</p></div></body></html>";
