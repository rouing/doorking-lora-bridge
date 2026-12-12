#include "web_server.h"

#include <ctype.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "config_store.h"
#include "device_identity.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "eth_mgr.h"
#include "log_ring.h"
#include "prov_mgr.h"
#include "usb_serial_host.h"
#include "wifi_mgr.h"
#include "ws_bridge.h"

static const char *TAG = "web_server";

#define MAX_CONFIG_BODY_LEN  2048
#define MAX_AT_BODY_LEN      512
#define AT_RX_BUF_SIZE       1024
#define OTA_BUF_SIZE         4096
#define PROV_RESP_BUF_SIZE   1024

static esp_timer_handle_t s_reboot_timer = NULL;

static void reboot_timer_cb(void *arg)
{
    (void)arg;
    ESP_LOGW(TAG, "Restarting system...");
    esp_restart();
}

static void schedule_reboot_ms(uint32_t delay_ms)
{
    if (s_reboot_timer == NULL) {
        const esp_timer_create_args_t args = {
            .callback = &reboot_timer_cb,
            .name = "reboot_tmr",
        };
        if (esp_timer_create(&args, &s_reboot_timer) != ESP_OK) {
            esp_restart();
            return;
        }
    }
    (void)esp_timer_stop(s_reboot_timer);
    if (esp_timer_start_once(s_reboot_timer, (uint64_t)delay_ms * 1000ULL) != ESP_OK) {
        esp_restart();
    }
}

static esp_err_t send_raw_json(httpd_req_t *req, const char *status, const char *json_str)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, json_str);
}

static esp_err_t send_json_response(httpd_req_t *req, const char *status, cJSON *root)
{
    char *json = cJSON_PrintUnformatted(root);
    if (!json) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "JSON encode failed");
        return ESP_FAIL;
    }
    esp_err_t err = send_raw_json(req, status, json);
    cJSON_free(json);
    return err;
}

static esp_err_t send_error_json(httpd_req_t *req, const char *status, const char *msg)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "ok", false);
    cJSON_AddStringToObject(root, "error", msg);
    esp_err_t err = send_json_response(req, status, root);
    cJSON_Delete(root);
    return err;
}

static const char *wifi_mode_str(wifi_mgr_mode_t m)
{
    switch (m) {
    case WIFI_MGR_MODE_OFF:
        return "OFF";
    case WIFI_MGR_MODE_STA:
        return "STA";
    case WIFI_MGR_MODE_AP:
        return "AP";
    case WIFI_MGR_MODE_APSTA:
        return "AP+STA";
    default:
        return "UNKNOWN";
    }
}

static bool parse_hex_or_int_u16(const cJSON *item, uint16_t *out)
{
    if (!item || !out) {
        return false;
    }
    if (cJSON_IsNumber(item)) {
        if (item->valueint < 0 || item->valueint > 0xFFFF) {
            return false;
        }
        *out = (uint16_t)item->valueint;
        return true;
    }
    if (cJSON_IsString(item) && item->valuestring != NULL) {
        const char *s = item->valuestring;
        while (*s && isspace((unsigned char)*s)) {
            s++;
        }
        if (*s == '\0') {
            *out = 0;
            return true;
        }
        char *end = NULL;
        unsigned long val = strtoul(s, &end, 16);
        if (end == s || val > 0xFFFFUL) {
            return false;
        }
        *out = (uint16_t)val;
        return true;
    }
    return false;
}

static const char INDEX_HTML[] =
"<!DOCTYPE html><html lang='en'><head><meta charset='utf-8'>"
"<meta name='viewport' content='width=device-width,initial-scale=1'>"
"<title>DKS LoRa Cloud WebSocket Bridge</title>"
"<style>"
":root{--bg:#0f172a;--card:#1e293b;--border:#334155;--text:#e2e8f0;--muted:#94a3b8;"
"--ok:#22c55e;--warn:#f59e0b;--err:#ef4444;--accent:#38bdf8;}"
"*{box-sizing:border-box}body{margin:0;font-family:system-ui,-apple-system,sans-serif;"
"background:var(--bg);color:var(--text);line-height:1.45;padding:16px}"
".wrap{max-width:860px;margin:0 auto}h1{font-size:1.35rem;margin:0 0 4px}"
".sub{color:var(--muted);font-size:.88rem;margin:0 0 16px}"
".grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(240px,1fr));gap:12px;margin-bottom:16px}"
".card{background:var(--card);border:1px solid var(--border);border-radius:10px;padding:14px;margin-bottom:14px}"
".card h2{font-size:1rem;margin:0 0 10px;display:flex;justify-content:space-between;align-items:center}"
".badge{font-size:.75rem;padding:2px 8px;border-radius:999px;font-weight:600;background:#334155}"
".b-ok{background:rgba(34,197,94,.2);color:var(--ok)}.b-warn{background:rgba(245,158,11,.2);color:var(--warn)}"
".b-err{background:rgba(239,68,68,.2);color:var(--err)}"
".kv{display:flex;justify-content:space-between;font-size:.86rem;padding:3px 0;border-bottom:1px solid rgba(51,65,85,.5)}"
".kv:last-child{border-bottom:none}.kv span:first-child{color:var(--muted)}"
".form-grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(200px,1fr));gap:10px}"
"label{display:block;font-size:.8rem;color:var(--muted);margin-bottom:3px}"
"input,select{width:100%;padding:8px 10px;border-radius:6px;border:1px solid var(--border);"
"background:#0f172a;color:var(--text);font-size:.9rem}"
"input[readonly]{opacity:.8;cursor:default}"
".row{display:flex;gap:8px;flex-wrap:wrap;margin-top:12px;align-items:center}"
"button{border:none;border-radius:6px;padding:8px 14px;font-size:.88rem;font-weight:600;cursor:pointer;"
"background:var(--accent);color:#0f172a}button:disabled{opacity:.5;cursor:not-allowed}"
".btn-sec{background:#334155;color:var(--text)}.btn-danger{background:var(--err);color:#fff}"
".msg{font-size:.85rem;margin-top:8px;min-height:1.2em}.msg.ok{color:var(--ok)}.msg.err{color:var(--err)}"
".prog{width:100%;height:10px;background:#0f172a;border-radius:6px;overflow:hidden;margin-top:8px;display:none}"
".prog-bar{height:100%;width:0%;background:var(--accent);transition:width .15s}"
".term{background:#020617;border:1px solid var(--border);border-radius:6px;padding:10px;"
"font-family:ui-monospace,SFMono-Regular,Menlo,monospace;font-size:.78rem;line-height:1.4;"
"max-height:280px;overflow:auto;white-space:pre-wrap;word-break:break-all;margin:10px 0 0;color:#cbd5e1}"
".notice{font-size:.82rem;color:var(--warn);margin:0 0 10px}"
".chk{display:inline-flex;align-items:center;gap:6px;margin:0;font-size:.84rem;color:var(--text);cursor:pointer;white-space:nowrap}"
".chk input{width:auto;margin:0}"
"</style></head><body><div class='wrap'>"
"<h1>DKS RS-232 / LoRa Cloud WebSocket Bridge</h1>"
"<p class='sub' id='sysInfo'>Loading device info...</p>"
"<div class='grid'>"
"<div class='card'><h2>Ethernet (PoE / W5500) <span class='badge' id='eBadge'>...</span></h2>"
"<div class='kv'><span>IP Address</span><span id='eIp'>-</span></div>"
"<div class='kv'><span>Link</span><span id='eLink'>-</span></div>"
"<div class='kv'><span>MAC</span><span id='eMac'>-</span></div></div>"
"<div class='card'><h2>USB LoRa Stick <span class='badge' id='uBadge'>...</span></h2>"
"<div class='kv'><span>VID : PID</span><span id='uVidPid'>-</span></div>"
"<div class='kv'><span>Line Coding</span><span id='uLine'>-</span></div>"
"<div class='kv'><span>USB RX</span><span id='uRx'>0 B</span></div>"
"<div class='kv'><span>USB TX</span><span id='uTx'>0 B</span></div></div>"
"<div class='card'><h2>Cloud WebSocket Bridge (wss://) <span class='badge' id='wsBadge'>...</span></h2>"
"<div class='kv'><span>Session</span><span id='wsSess'>-</span></div>"
"<div class='kv'><span>SNTP Clock</span><span id='wsSntp'>-</span></div>"
"<div class='kv'><span>Provisioning</span><span id='provStat'>-</span></div>"
"<div class='kv'><span>Backoff / Last Code</span><span id='wsDiag'>-</span></div>"
"<div class='kv'><span>WS RX (to Serial)</span><span id='wsRx'>0 B</span></div>"
"<div class='kv'><span>WS TX (from Serial)</span><span id='wsTx'>0 B</span></div>"
"<div class='kv'><span>Dropped / Queue</span><span id='wsDrop'>0 B / 0 B</span></div></div>"
"<div class='card'><h2>Wi-Fi <span class='badge' id='wBadge'>...</span></h2>"
"<div class='kv'><span>Mode</span><span id='wMode'>-</span></div>"
"<div class='kv'><span>STA IP</span><span id='wIp'>-</span></div>"
"<div class='kv'><span>AP SSID / IP</span><span id='wAp'>-</span></div>"
"<div class='kv'><span>RSSI</span><span id='wRssi'>-</span></div></div>"
"</div>"
"<div class='card'><h2>Configuration</h2><form id='cfgForm'>"
"<div class='form-grid'>"
"<div><label>Device ID (ECDSA P-256)</label><input id='device_id' readonly></div>"
"<div><label>Ethernet IP Mode</label><select id='eth_use_static'>"
"<option value='0'>DHCP (Auto)</option><option value='1'>Static IP</option></select></div>"
"<div><label>Ethernet Static IP</label><input id='eth_ip' maxlength='15' placeholder='192.168.1.50'></div>"
"<div><label>Ethernet Netmask</label><input id='eth_netmask' maxlength='15' placeholder='255.255.255.0'></div>"
"<div><label>Ethernet Gateway</label><input id='eth_gateway' maxlength='15' placeholder='192.168.1.1'></div>"
"<div><label>Ethernet DNS</label><input id='eth_dns' maxlength='15' placeholder='1.1.1.1'></div>"
"<div><label>Wi-Fi SSID (Optional)</label><input id='wifi_ssid' maxlength='32'></div>"
"<div><label>Wi-Fi Password</label><input id='wifi_pass' type='password' maxlength='64' placeholder='Leave blank to keep existing'></div>"
"<div><label>Hostname</label><input id='hostname' maxlength='32' required></div>"
"<div><label>Server URL (wss://...)</label><input id='server_url' maxlength='191' placeholder='wss://host/api/bridge/v1'></div>"
"<div><label>Baud Rate</label><select id='baud_rate'>"
"<option value='1200'>1200</option><option value='2400'>2400</option>"
"<option value='4800'>4800</option><option value='9600'>9600</option>"
"<option value='19200'>19200 (DoorKing)</option><option value='38400'>38400</option>"
"<option value='57600'>57600</option><option value='115200'>115200 (Waveshare)</option>"
"</select></div>"
"<div><label>Data Bits</label><select id='data_bits'><option value='8'>8</option><option value='7'>7</option></select></div>"
"<div><label>Parity</label><select id='parity'><option value='0'>None</option><option value='1'>Odd</option><option value='2'>Even</option></select></div>"
"<div><label>Stop Bits</label><select id='stop_bits'><option value='0'>1</option><option value='2'>2</option></select></div>"
"<div><label>USB VID (hex, 0000=Auto)</label><input id='usb_vid' maxlength='4' placeholder='0000'></div>"
"<div><label>USB PID (hex, 0000=Auto)</label><input id='usb_pid' maxlength='4' placeholder='0000'></div>"
"</div>"
"<div class='row'>"
"<button type='submit'>Save Configuration</button>"
"<button type='button' class='btn-sec' id='btnReboot'>Reboot</button>"
"<button type='button' class='btn-danger' id='btnReset'>Factory Reset</button>"
"</div><div class='msg' id='cfgMsg'></div></form></div>"
"<div class='card'><h2>LoRa AT Config <span class='badge' id='atBadge'>...</span></h2>"
"<p class='notice'>AT commands are disabled while a cloud session is open. Use Enter AT (+++) with CRLF first.</p>"
"<div class='row'>"
"<button type='button' class='btn-sec at-btn' data-cmd='+++' data-crlf='1'>Enter AT (+++)</button>"
"<button type='button' class='btn-sec at-btn' data-cmd='AT+HELP' data-crlf='1'>AT+HELP</button>"
"<button type='button' class='btn-sec at-btn' data-cmd='AT+VER?' data-crlf='1'>AT+VER?</button>"
"<button type='button' class='btn-sec at-btn' data-cmd='AT+FREQ?' data-crlf='1'>AT+FREQ?</button>"
"<button type='button' class='btn-sec at-btn' data-cmd='AT+SF?' data-crlf='1'>AT+SF?</button>"
"<button type='button' class='btn-sec at-btn' data-cmd='AT+BW?' data-crlf='1'>AT+BW?</button>"
"<button type='button' class='btn-sec at-btn' data-cmd='AT+TXP?' data-crlf='1'>AT+TXP?</button>"
"<button type='button' class='btn-sec at-btn' data-cmd='AT+EXIT' data-crlf='1'>AT+EXIT</button>"
"</div>"
"<div class='row'>"
"<input id='atCmd' maxlength='128' placeholder='Custom AT command (e.g. AT+VER?)' style='flex:1;min-width:180px'>"
"<label class='chk'><input type='checkbox' id='atCrlf' checked>CRLF</label>"
"<button type='button' class='at-btn' id='btnAtSend'>Send</button>"
"<button type='button' class='btn-sec' id='btnAtClear'>Clear</button>"
"</div>"
"<div class='msg' id='atMsg'></div>"
"<pre class='term' id='atOut'></pre></div>"
"<div class='card'><h2>Live Log Console <span class='badge' id='logBadge'>Idle</span></h2>"
"<div class='row'>"
"<label class='chk'><input type='checkbox' id='logAuto' checked>Auto-refresh</label>"
"<button type='button' class='btn-sec' id='btnLogRefresh'>Refresh</button>"
"<button type='button' class='btn-sec' id='btnLogCopy'>Copy</button>"
"<button type='button' class='btn-danger' id='btnLogClear'>Clear</button>"
"</div>"
"<div class='msg' id='logMsg'></div>"
"<pre class='term' id='logOut'>Loading logs...</pre></div>"
"<div class='card'><h2>Firmware OTA Update</h2>"
"<div class='row'><input type='file' id='otaFile' accept='.bin' style='max-width:340px'>"
"<button type='button' id='btnOta'>Upload Firmware</button></div>"
"<div class='prog' id='otaProg'><div class='prog-bar' id='otaBar'></div></div>"
"<div class='msg' id='otaMsg'></div></div>"
"</div>"
"<script>"
"const $=id=>document.getElementById(id);"
"const fmtB=n=>n<1024?n+' B':n<1048576?(n/1024).toFixed(1)+' KB':(n/1048576).toFixed(2)+' MB';"
"const fmtUp=s=>{const d=Math.floor(s/86400),h=Math.floor(s%86400/3600),m=Math.floor(s%3600/60),x=s%60;"
"return (d?d+'d ':'')+(h?h+'h ':'')+(m?m+'m ':'')+x+'s';};"
"const hex4=v=>(v||0).toString(16).toUpperCase().padStart(4,'0');"
"const setBadge=(el,txt,cls)=>{el.textContent=txt;el.className='badge '+cls;};"
"function syncEthFields(){const st=$('eth_use_static').value==='1';"
"['eth_ip','eth_netmask','eth_gateway','eth_dns'].forEach(id=>{$(id).disabled=!st;});}"
"$('eth_use_static').addEventListener('change',syncEthFields);"
"async function pollStatus(){try{const r=await fetch('/api/status');if(!r.ok)return;const s=await r.json();"
"const pv=s.prov_open?`Open (${s.prov_remaining_s}s)`:'Closed';"
"$('sysInfo').textContent=`ID ${s.device_id||'-'}  |  Firmware ${s.app_version}  |  Provisioning ${pv}  |  Uptime ${fmtUp(s.uptime_sec)}  |  Free Heap ${fmtB(s.free_heap)}`;"
"$('provStat').textContent=(s.provisioned?'Provisioned':'Unprovisioned')+' / '+pv;"
"if(s.eth.has_ip)setBadge($('eBadge'),'Connected','b-ok');"
"else if(s.eth.link_up)setBadge($('eBadge'),'Link Up (No IP)','b-warn');"
"else setBadge($('eBadge'),'Disconnected','b-err');"
"$('eIp').textContent=s.eth.ip||'—';"
"$('eLink').textContent=s.eth.link_up?`${s.eth.speed_mbps} Mbps ${s.eth.full_duplex?'Full':'Half'}`:'Down';"
"$('eMac').textContent=s.eth.mac||'—';"
"if(s.wifi.mode==='OFF')setBadge($('wBadge'),'Off (Wired)','b-ok');"
"else setBadge($('wBadge'),s.wifi.connected?'Connected':'AP Fallback',s.wifi.connected?'b-ok':'b-warn');"
"$('wMode').textContent=s.wifi.mode;$('wIp').textContent=s.wifi.ip_str||'—';"
"$('wAp').textContent=(s.wifi.ap_ssid||'—')+(s.wifi.ap_ip_str?' ('+s.wifi.ap_ip_str+')':'');"
"$('wRssi').textContent=s.wifi.connected?(s.wifi.rssi+' dBm'):'—';"
"setBadge($('uBadge'),s.usb.connected?'Connected':'Waiting',s.usb.connected?'b-ok':'b-warn');"
"$('uVidPid').textContent=s.usb.connected?(hex4(s.usb.vid)+':'+hex4(s.usb.pid)):'—';"
"const pMap=['N','O','E'];const sb=s.usb.stop_bits===2?2:1;"
"$('uLine').textContent=`${s.usb.baud_rate} ${s.usb.data_bits}${pMap[s.usb.parity]||'N'}${sb}`;"
"$('uRx').textContent=fmtB(s.usb.rx_bytes);$('uTx').textContent=fmtB(s.usb.tx_bytes);"
"if(s.ws.connected)setBadge($('wsBadge'),s.ws.session_open?'Session Open':'Connected','b-ok');"
"else if(s.ws.backoff_s>0)setBadge($('wsBadge'),'Backoff '+s.ws.backoff_s+'s','b-warn');"
"else setBadge($('wsBadge'),'Disconnected','b-err');"
"$('wsSess').textContent=s.ws.session_open?'Open':'Closed';"
"$('wsSntp').textContent=s.ws.sntp_synced?'Synced':'Waiting';"
"const dParts=[];if(s.ws.backoff_s>0)dParts.push('Retry '+s.ws.backoff_s+'s');"
"if(s.ws.last_http_status)dParts.push('HTTP '+s.ws.last_http_status);"
"if(s.ws.last_close_code)dParts.push('WS '+s.ws.last_close_code);"
"if(s.ws.last_error)dParts.push(s.ws.last_error);"
"$('wsDiag').textContent=dParts.length?dParts.join(' / '):'OK';"
"$('wsRx').textContent=fmtB(s.ws.rx_bytes);$('wsTx').textContent=fmtB(s.ws.tx_bytes);"
"$('wsDrop').textContent=fmtB(s.ws.dropped)+' / '+fmtB(s.ws.tx_buf_used);"
"updateAtState(s.ws.session_open,s.usb.connected);"
"}catch(e){}}"
"async function loadConfig(){try{const r=await fetch('/api/config');if(!r.ok)return;const c=await r.json();"
"$('device_id').value=c.device_id||'';"
"$('eth_use_static').value=c.eth_use_static?'1':'0';"
"$('eth_ip').value=c.eth_ip||'';$('eth_netmask').value=c.eth_netmask||'255.255.255.0';"
"$('eth_gateway').value=c.eth_gateway||'';$('eth_dns').value=c.eth_dns||'';"
"syncEthFields();"
"$('wifi_ssid').value=c.wifi_ssid||'';"
"$('wifi_pass').placeholder=c.has_wifi_pass?'Saved (leave blank to keep)':'No password set';"
"$('hostname').value=c.hostname||'';$('server_url').value=c.server_url||'';"
"$('baud_rate').value=String(c.baud_rate||19200);$('data_bits').value=String(c.data_bits||8);"
"$('parity').value=String(c.parity||0);$('stop_bits').value=String(c.stop_bits||0);"
"$('usb_vid').value=hex4(c.usb_vid);$('usb_pid').value=hex4(c.usb_pid);}catch(e){}}"
"$('cfgForm').addEventListener('submit',async e=>{e.preventDefault();const m=$('cfgMsg');m.className='msg';m.textContent='Saving...';"
"const payload={eth_use_static:$('eth_use_static').value==='1',eth_ip:$('eth_ip').value.trim(),"
"eth_netmask:$('eth_netmask').value.trim(),eth_gateway:$('eth_gateway').value.trim(),eth_dns:$('eth_dns').value.trim(),"
"wifi_ssid:$('wifi_ssid').value.trim(),wifi_pass:$('wifi_pass').value,"
"hostname:$('hostname').value.trim(),server_url:$('server_url').value.trim(),"
"baud_rate:Number($('baud_rate').value),data_bits:Number($('data_bits').value),"
"parity:Number($('parity').value),stop_bits:Number($('stop_bits').value),"
"usb_vid:$('usb_vid').value.trim()||'0000',usb_pid:$('usb_pid').value.trim()||'0000'};"
"try{const r=await fetch('/api/config',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(payload)});"
"const j=await r.json();if(!r.ok||!j.ok){m.className='msg err';m.textContent=j.error||'Save failed';return;}"
"$('wifi_pass').value='';m.className='msg ok';"
"m.textContent=j.reboot_required?'Saved. Serial updated live; reboot required for Ethernet/Wi-Fi/WebSocket/USB filter changes.':'Saved and applied live.';"
"loadConfig();pollStatus();}catch(err){m.className='msg err';m.textContent='Network error';}});"
"$('btnReboot').onclick=async()=>{if(!confirm('Reboot device now?'))return;"
"await fetch('/api/reboot',{method:'POST'});$('cfgMsg').className='msg ok';$('cfgMsg').textContent='Rebooting...';};"
"$('btnReset').onclick=async()=>{if(!confirm('Factory reset all settings and reboot? (Device ECDSA identity is preserved)'))return;"
"await fetch('/api/factory-reset',{method:'POST'});$('cfgMsg').className='msg ok';$('cfgMsg').textContent='Factory reset complete. Rebooting...';};"
"$('btnOta').onclick=()=>{const f=$('otaFile').files[0];const m=$('otaMsg');if(!f){m.className='msg err';m.textContent='Select a .bin firmware file first.';return;}"
"$('btnOta').disabled=true;$('otaProg').style.display='block';$('otaBar').style.width='0%';m.className='msg';m.textContent='Uploading...';"
"const xhr=new XMLHttpRequest();xhr.open('POST','/api/ota',true);xhr.setRequestHeader('Content-Type','application/octet-stream');"
"xhr.upload.onprogress=e=>{if(e.lengthComputable){const p=Math.round(e.loaded/e.total*100);$('otaBar').style.width=p+'%';m.textContent='Uploading '+p+'%...';}};"
"xhr.onload=()=>{if(xhr.status===200){$('otaBar').style.width='100%';m.className='msg ok';m.textContent='OTA complete! Rebooting, reloading in 8s...';setTimeout(()=>location.reload(),8000);}"
"else{m.className='msg err';m.textContent='OTA failed: '+xhr.responseText;$('btnOta').disabled=false;}};"
"xhr.onerror=()=>{m.className='msg err';m.textContent='Upload error';$('btnOta').disabled=false;};xhr.send(f);};"
"let atBlocked=false,atBusy=false;"
"function updateAtState(sessOpen,usbConn){"
"atBlocked=sessOpen||!usbConn;"
"if(sessOpen)setBadge($('atBadge'),'Session Open','b-warn');"
"else if(!usbConn)setBadge($('atBadge'),'USB Disconnected','b-err');"
"else setBadge($('atBadge'),'Ready','b-ok');"
"document.querySelectorAll('.at-btn').forEach(b=>{b.disabled=atBlocked||atBusy;});}"
"function appendAtLog(line){const el=$('atOut');el.textContent+=(el.textContent?'\\n':'')+line;el.scrollTop=el.scrollHeight;}"
"async function sendAt(cmd,appendCrlf){if(!cmd||atBusy)return;const m=$('atMsg');atBusy=true;"
"document.querySelectorAll('.at-btn').forEach(b=>{b.disabled=true;});m.className='msg';m.textContent='Sending '+cmd+'...';"
"appendAtLog('> '+cmd+(appendCrlf?' [CRLF]':' [RAW]'));"
"try{const r=await fetch('/api/lora/at',{method:'POST',headers:{'Content-Type':'application/json'},"
"body:JSON.stringify({cmd,append_crlf:!!appendCrlf,wait_ms:400})});"
"const j=await r.json();if(!r.ok||!j.ok){m.className='msg err';m.textContent=j.error||'AT command failed';"
"appendAtLog('! ERROR: '+(j.error||r.status));return;}"
"m.className='msg ok';m.textContent='Received '+j.bytes+' bytes';"
"appendAtLog(j.bytes>0?j.response.replace(/\\r\\n/g,'\\n').trimEnd():'(no response)');}"
"catch(err){m.className='msg err';m.textContent='Network error';appendAtLog('! ERROR: Network error');}"
"finally{atBusy=false;document.querySelectorAll('.at-btn').forEach(b=>{b.disabled=atBlocked;});}}"
"document.querySelectorAll('.at-btn[data-cmd]').forEach(b=>{b.onclick=()=>sendAt(b.dataset.cmd,b.dataset.crlf==='1');});"
"$('btnAtSend').onclick=()=>{const cmd=$('atCmd').value;if(cmd)sendAt(cmd,$('atCrlf').checked);};"
"$('atCmd').addEventListener('keydown',e=>{if(e.key==='Enter'){e.preventDefault();$('btnAtSend').click();}});"
"$('btnAtClear').onclick=()=>{$('atOut').textContent='';$('atMsg').textContent='';};"
"async function fetchLogs(){try{const r=await fetch('/api/logs');if(!r.ok)return;const txt=await r.text();"
"const el=$('logOut');const atBottom=(el.scrollHeight-el.scrollTop-el.clientHeight)<40;"
"el.textContent=txt||'(log buffer empty)';if(atBottom)el.scrollTop=el.scrollHeight;"
"setBadge($('logBadge'),fmtB(txt.length),'b-ok');}catch(e){setBadge($('logBadge'),'Error','b-err');}}"
"$('btnLogRefresh').onclick=fetchLogs;"
"$('btnLogCopy').onclick=async()=>{const m=$('logMsg');const t=$('logOut').textContent;"
"try{if(navigator.clipboard&&navigator.clipboard.writeText){await navigator.clipboard.writeText(t);}"
"else{const ta=document.createElement('textarea');ta.value=t;document.body.appendChild(ta);ta.select();document.execCommand('copy');ta.remove();}"
"m.className='msg ok';m.textContent='Logs copied to clipboard.';}catch(e){m.className='msg err';m.textContent='Copy failed.';}};"
"$('btnLogClear').onclick=async()=>{const m=$('logMsg');try{const r=await fetch('/api/logs/clear',{method:'POST'});"
"if(r.ok){$('logOut').textContent='(log buffer empty)';setBadge($('logBadge'),'0 B','b-ok');m.className='msg ok';m.textContent='Log buffer cleared.';}}"
"catch(e){m.className='msg err';m.textContent='Failed to clear logs.';}};"
"loadConfig();pollStatus();fetchLogs();"
"setInterval(()=>{pollStatus();if($('logAuto').checked)fetchLogs();},2000);"
"</script></body></html>";

static esp_err_t handle_index_get(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    return httpd_resp_send(req, INDEX_HTML, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t handle_status_get(httpd_req_t *req)
{
    eth_status_t eth;
    wifi_status_t wifi;
    usb_host_status_t usb;
    ws_bridge_status_t ws;
    bridge_config_t cfg;

    eth_mgr_get_status(&eth);
    wifi_mgr_get_status(&wifi);
    usb_serial_host_get_status(&usb);
    ws_bridge_get_status(&ws);
    config_store_get(&cfg);

    const esp_app_desc_t *app_desc = esp_app_get_description();

    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "device_id", device_identity_get_id());
    cJSON_AddBoolToObject(root, "provisioned", config_store_is_provisioned(&cfg));
    cJSON_AddBoolToObject(root, "prov_open", prov_mgr_is_open());
    cJSON_AddNumberToObject(root, "prov_remaining_s", (double)prov_mgr_remaining_s());

    cJSON *j_eth = cJSON_AddObjectToObject(root, "eth");
    cJSON_AddBoolToObject(j_eth, "link_up", eth.link_up);
    cJSON_AddBoolToObject(j_eth, "has_ip", eth.has_ip);
    cJSON_AddStringToObject(j_eth, "ip", eth.ip_str);
    cJSON_AddStringToObject(j_eth, "mac", eth.mac_str);
    cJSON_AddNumberToObject(j_eth, "speed_mbps", eth.speed_mbps);
    cJSON_AddBoolToObject(j_eth, "full_duplex", eth.full_duplex);

    cJSON *j_wifi = cJSON_AddObjectToObject(root, "wifi");
    cJSON_AddStringToObject(j_wifi, "mode", wifi_mode_str(wifi.mode));
    cJSON_AddBoolToObject(j_wifi, "connected", wifi.connected);
    cJSON_AddStringToObject(j_wifi, "ip_str", wifi.ip_str);
    cJSON_AddStringToObject(j_wifi, "ap_ip_str", wifi.ap_ip_str);
    cJSON_AddStringToObject(j_wifi, "ap_ssid", wifi.ap_ssid);
    cJSON_AddStringToObject(j_wifi, "sta_ssid", wifi.sta_ssid);
    cJSON_AddNumberToObject(j_wifi, "rssi", wifi.rssi);

    cJSON *j_usb = cJSON_AddObjectToObject(root, "usb");
    cJSON_AddBoolToObject(j_usb, "connected", usb.connected);
    cJSON_AddNumberToObject(j_usb, "vid", usb.vid);
    cJSON_AddNumberToObject(j_usb, "pid", usb.pid);
    cJSON_AddNumberToObject(j_usb, "baud_rate", (double)usb.baud_rate);
    cJSON_AddNumberToObject(j_usb, "data_bits", usb.data_bits);
    cJSON_AddNumberToObject(j_usb, "parity", usb.parity);
    cJSON_AddNumberToObject(j_usb, "stop_bits", usb.stop_bits);
    cJSON_AddNumberToObject(j_usb, "rx_bytes", (double)usb.rx_bytes);
    cJSON_AddNumberToObject(j_usb, "tx_bytes", (double)usb.tx_bytes);

    cJSON *j_ws = cJSON_AddObjectToObject(root, "ws");
    cJSON_AddBoolToObject(j_ws, "connected", ws.connected);
    cJSON_AddBoolToObject(j_ws, "session_open", ws.session_open);
    cJSON_AddBoolToObject(j_ws, "sntp_synced", ws.sntp_synced);
    cJSON_AddBoolToObject(j_ws, "net_up", ws.net_up);
    cJSON_AddBoolToObject(j_ws, "dns_ok", ws.dns_ok);
    cJSON_AddBoolToObject(j_ws, "tls_ok", ws.tls_ok);
    cJSON_AddBoolToObject(j_ws, "server_reached", ws.server_reached);
    cJSON_AddBoolToObject(j_ws, "authenticated", ws.authenticated);
    cJSON_AddStringToObject(j_ws, "server_state", ws_bridge_server_state_str(ws.server_state));
    cJSON_AddStringToObject(j_ws, "last_error", ws.last_error);
    cJSON_AddNumberToObject(j_ws, "backoff_s", (double)ws.backoff_s);
    cJSON_AddNumberToObject(j_ws, "last_http_status", ws.last_http_status);
    cJSON_AddNumberToObject(j_ws, "last_close_code", ws.last_close_code);
    cJSON_AddNumberToObject(j_ws, "rx_bytes", (double)ws.rx_bytes);
    cJSON_AddNumberToObject(j_ws, "tx_bytes", (double)ws.tx_bytes);
    cJSON_AddNumberToObject(j_ws, "dropped", (double)ws.dropped);
    cJSON_AddNumberToObject(j_ws, "tx_buf_used", (double)ws.tx_buf_used);

    cJSON_AddNumberToObject(root, "uptime_sec", (double)(esp_timer_get_time() / 1000000ULL));
    cJSON_AddNumberToObject(root, "free_heap", (double)esp_get_free_heap_size());
    cJSON_AddStringToObject(root, "app_version", app_desc ? app_desc->version : "unknown");

    esp_err_t err = send_json_response(req, HTTPD_200, root);
    cJSON_Delete(root);
    return err;
}

static esp_err_t handle_config_get(httpd_req_t *req)
{
    bridge_config_t cfg;
    config_store_get(&cfg);

    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "device_id", device_identity_get_id());
    cJSON_AddBoolToObject(root, "eth_use_static", cfg.eth_use_static);
    cJSON_AddStringToObject(root, "eth_ip", cfg.eth_ip);
    cJSON_AddStringToObject(root, "eth_netmask", cfg.eth_netmask);
    cJSON_AddStringToObject(root, "eth_gateway", cfg.eth_gateway);
    cJSON_AddStringToObject(root, "eth_dns", cfg.eth_dns);
    cJSON_AddStringToObject(root, "wifi_ssid", cfg.wifi_ssid);
    cJSON_AddBoolToObject(root, "has_wifi_pass", cfg.wifi_pass[0] != '\0');
    cJSON_AddStringToObject(root, "hostname", cfg.hostname);
    cJSON_AddStringToObject(root, "server_url", cfg.server_url);
    cJSON_AddNumberToObject(root, "baud_rate", (double)cfg.baud_rate);
    cJSON_AddNumberToObject(root, "data_bits", cfg.data_bits);
    cJSON_AddNumberToObject(root, "parity", cfg.parity);
    cJSON_AddNumberToObject(root, "stop_bits", cfg.stop_bits);
    cJSON_AddNumberToObject(root, "usb_vid", cfg.usb_vid);
    cJSON_AddNumberToObject(root, "usb_pid", cfg.usb_pid);

    esp_err_t err = send_json_response(req, HTTPD_200, root);
    cJSON_Delete(root);
    return err;
}

static esp_err_t handle_config_post(httpd_req_t *req)
{
    if (req->content_len <= 0 || req->content_len > MAX_CONFIG_BODY_LEN) {
        return send_error_json(req, HTTPD_400, "Invalid request body length");
    }

    char *body = calloc(1, (size_t)req->content_len + 1);
    if (!body) {
        return send_error_json(req, HTTPD_500, "Out of memory");
    }

    int received = 0;
    while (received < req->content_len) {
        int ret = httpd_req_recv(req, body + received, (size_t)(req->content_len - received));
        if (ret <= 0) {
            free(body);
            return send_error_json(req, HTTPD_400, "Failed reading body");
        }
        received += ret;
    }

    cJSON *json = cJSON_Parse(body);
    free(body);
    if (!json || !cJSON_IsObject(json)) {
        if (json) {
            cJSON_Delete(json);
        }
        return send_error_json(req, HTTPD_400, "Invalid JSON");
    }

    bridge_config_t cur;
    config_store_get(&cur);
    bridge_config_t next = cur;

    const cJSON *it = NULL;
    if ((it = cJSON_GetObjectItemCaseSensitive(json, "eth_use_static")) != NULL && cJSON_IsBool(it)) {
        next.eth_use_static = cJSON_IsTrue(it);
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(json, "eth_ip")) != NULL && cJSON_IsString(it)) {
        strncpy(next.eth_ip, it->valuestring, sizeof(next.eth_ip) - 1);
        next.eth_ip[sizeof(next.eth_ip) - 1] = '\0';
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(json, "eth_netmask")) != NULL && cJSON_IsString(it)) {
        strncpy(next.eth_netmask, it->valuestring, sizeof(next.eth_netmask) - 1);
        next.eth_netmask[sizeof(next.eth_netmask) - 1] = '\0';
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(json, "eth_gateway")) != NULL && cJSON_IsString(it)) {
        strncpy(next.eth_gateway, it->valuestring, sizeof(next.eth_gateway) - 1);
        next.eth_gateway[sizeof(next.eth_gateway) - 1] = '\0';
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(json, "eth_dns")) != NULL && cJSON_IsString(it)) {
        strncpy(next.eth_dns, it->valuestring, sizeof(next.eth_dns) - 1);
        next.eth_dns[sizeof(next.eth_dns) - 1] = '\0';
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(json, "wifi_ssid")) != NULL && cJSON_IsString(it)) {
        strncpy(next.wifi_ssid, it->valuestring, sizeof(next.wifi_ssid) - 1);
        next.wifi_ssid[sizeof(next.wifi_ssid) - 1] = '\0';
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(json, "wifi_pass")) != NULL && cJSON_IsString(it)) {
        if (it->valuestring[0] != '\0') {
            strncpy(next.wifi_pass, it->valuestring, sizeof(next.wifi_pass) - 1);
            next.wifi_pass[sizeof(next.wifi_pass) - 1] = '\0';
        }
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(json, "hostname")) != NULL && cJSON_IsString(it)) {
        strncpy(next.hostname, it->valuestring, sizeof(next.hostname) - 1);
        next.hostname[sizeof(next.hostname) - 1] = '\0';
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(json, "server_url")) != NULL && cJSON_IsString(it)) {
        if (it->valuestring[0] != '\0' && !config_store_is_host_allowed(it->valuestring)) {
            cJSON_Delete(json);
            return send_error_json(req, HTTPD_400, "server_url host is not allowed");
        }
        strncpy(next.server_url, it->valuestring, sizeof(next.server_url) - 1);
        next.server_url[sizeof(next.server_url) - 1] = '\0';
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(json, "baud_rate")) != NULL && cJSON_IsNumber(it)) {
        if (it->valueint < CONFIG_MIN_BAUD_RATE || it->valueint > CONFIG_MAX_BAUD_RATE) {
            cJSON_Delete(json);
            return send_error_json(req, HTTPD_400, "baud_rate must be 1200..115200");
        }
        next.baud_rate = (uint32_t)it->valueint;
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(json, "data_bits")) != NULL && cJSON_IsNumber(it)) {
        next.data_bits = (uint8_t)it->valueint;
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(json, "parity")) != NULL && cJSON_IsNumber(it)) {
        next.parity = (uint8_t)it->valueint;
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(json, "stop_bits")) != NULL && cJSON_IsNumber(it)) {
        next.stop_bits = (uint8_t)it->valueint;
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(json, "usb_vid")) != NULL) {
        if (!parse_hex_or_int_u16(it, &next.usb_vid)) {
            cJSON_Delete(json);
            return send_error_json(req, HTTPD_400, "Invalid usb_vid");
        }
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(json, "usb_pid")) != NULL) {
        if (!parse_hex_or_int_u16(it, &next.usb_pid)) {
            cJSON_Delete(json);
            return send_error_json(req, HTTPD_400, "Invalid usb_pid");
        }
    }
    cJSON_Delete(json);

    if (!config_store_validate(&next)) {
        return send_error_json(req, HTTPD_400, "Configuration validation failed");
    }

    esp_err_t err = config_store_save(&next);
    if (err != ESP_OK) {
        return send_error_json(req, HTTPD_500, "Failed to persist configuration");
    }

    (void)usb_serial_host_apply_line_coding(next.baud_rate, next.data_bits, next.parity, next.stop_bits);

    bool reboot_required = (cur.eth_use_static != next.eth_use_static) ||
                           (strcmp(cur.eth_ip, next.eth_ip) != 0) ||
                           (strcmp(cur.eth_netmask, next.eth_netmask) != 0) ||
                           (strcmp(cur.eth_gateway, next.eth_gateway) != 0) ||
                           (strcmp(cur.eth_dns, next.eth_dns) != 0) ||
                           (strcmp(cur.wifi_ssid, next.wifi_ssid) != 0) ||
                           (strcmp(cur.wifi_pass, next.wifi_pass) != 0) ||
                           (strcmp(cur.hostname, next.hostname) != 0) ||
                           (strcmp(cur.server_url, next.server_url) != 0) ||
                           (cur.usb_vid != next.usb_vid) ||
                           (cur.usb_pid != next.usb_pid);

    cJSON *resp = cJSON_CreateObject();
    cJSON_AddBoolToObject(resp, "ok", true);
    cJSON_AddBoolToObject(resp, "reboot_required", reboot_required);
    err = send_json_response(req, HTTPD_200, resp);
    cJSON_Delete(resp);
    return err;
}

static esp_err_t handle_prov_info_get(httpd_req_t *req)
{
    char *resp = malloc(PROV_RESP_BUF_SIZE);
    if (!resp) {
        return send_error_json(req, HTTPD_500, "Out of memory");
    }

    esp_err_t err = prov_mgr_build_info_json(resp, PROV_RESP_BUF_SIZE);
    if (err != ESP_OK) {
        free(resp);
        return send_error_json(req, HTTPD_500, "Failed building provisioning info");
    }

    err = send_raw_json(req, HTTPD_200, resp);
    free(resp);
    return err;
}

static esp_err_t handle_prov_cmd_post(httpd_req_t *req)
{
    if (req->content_len <= 0 || req->content_len > MAX_CONFIG_BODY_LEN) {
        return send_error_json(req, HTTPD_400, "Invalid request body length");
    }

    char *body = calloc(1, (size_t)req->content_len + 1);
    if (!body) {
        return send_error_json(req, HTTPD_500, "Out of memory");
    }

    int received = 0;
    while (received < req->content_len) {
        int ret = httpd_req_recv(req, body + received, (size_t)(req->content_len - received));
        if (ret <= 0) {
            free(body);
            return send_error_json(req, HTTPD_400, "Failed reading body");
        }
        received += ret;
    }

    char *resp = malloc(PROV_RESP_BUF_SIZE);
    if (!resp) {
        free(body);
        return send_error_json(req, HTTPD_500, "Out of memory");
    }

    esp_err_t err = prov_mgr_handle_json(body, resp, PROV_RESP_BUF_SIZE);
    free(body);
    if (err != ESP_OK) {
        free(resp);
        return send_error_json(req, HTTPD_500, "Provisioning command failed");
    }

    const char *http_status = (strstr(resp, "\"provisioning_window_closed\"") != NULL)
                                  ? "403 Forbidden"
                                  : HTTPD_200;
    err = send_raw_json(req, http_status, resp);
    free(resp);
    return err;
}

static esp_err_t handle_ota_post(httpd_req_t *req)
{
    if (req->content_len <= 0) {
        return send_error_json(req, HTTPD_400, "Empty OTA payload");
    }

    const esp_partition_t *update_part = esp_ota_get_next_update_partition(NULL);
    if (!update_part) {
        return send_error_json(req, HTTPD_500, "No OTA partition available");
    }

    ESP_LOGI(TAG, "Starting OTA update (%d bytes) -> partition '%s'", req->content_len, update_part->label);

    esp_ota_handle_t ota_handle = 0;
    esp_err_t err = esp_ota_begin(update_part, OTA_WITH_SEQUENTIAL_WRITES, &ota_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_begin failed: %s", esp_err_to_name(err));
        return send_error_json(req, HTTPD_500, "esp_ota_begin failed");
    }

    uint8_t *buf = malloc(OTA_BUF_SIZE);
    if (!buf) {
        esp_ota_abort(ota_handle);
        return send_error_json(req, HTTPD_500, "Out of memory");
    }

    int remaining = req->content_len;
    int total_written = 0;
    int timeouts = 0;

    while (remaining > 0) {
        int to_read = remaining < OTA_BUF_SIZE ? remaining : OTA_BUF_SIZE;
        int ret = httpd_req_recv(req, (char *)buf, (size_t)to_read);
        if (ret == HTTPD_SOCK_ERR_TIMEOUT) {
            if (++timeouts > 5) {
                free(buf);
                esp_ota_abort(ota_handle);
                return send_error_json(req, HTTPD_408, "OTA receive timeout");
            }
            continue;
        }
        if (ret <= 0) {
            free(buf);
            esp_ota_abort(ota_handle);
            return send_error_json(req, HTTPD_400, "OTA receive aborted");
        }
        timeouts = 0;

        err = esp_ota_write(ota_handle, buf, (size_t)ret);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "esp_ota_write failed: %s", esp_err_to_name(err));
            free(buf);
            esp_ota_abort(ota_handle);
            return send_error_json(req, HTTPD_500, "esp_ota_write failed");
        }
        remaining -= ret;
        total_written += ret;
    }

    free(buf);

    err = esp_ota_end(ota_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_end failed: %s", esp_err_to_name(err));
        return send_error_json(req, HTTPD_400, "Invalid firmware image");
    }

    err = esp_ota_set_boot_partition(update_part);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_set_boot_partition failed: %s", esp_err_to_name(err));
        return send_error_json(req, HTTPD_500, "Failed setting boot partition");
    }

    ESP_LOGI(TAG, "OTA update succeeded (%d bytes); rebooting in 1s", total_written);

    cJSON *resp = cJSON_CreateObject();
    cJSON_AddBoolToObject(resp, "ok", true);
    cJSON_AddNumberToObject(resp, "bytes", total_written);
    cJSON_AddStringToObject(resp, "message", "OTA complete, rebooting...");
    err = send_json_response(req, HTTPD_200, resp);
    cJSON_Delete(resp);

    schedule_reboot_ms(1000);
    return err;
}

static esp_err_t handle_reboot_post(httpd_req_t *req)
{
    cJSON *resp = cJSON_CreateObject();
    cJSON_AddBoolToObject(resp, "ok", true);
    cJSON_AddStringToObject(resp, "message", "Rebooting...");
    esp_err_t err = send_json_response(req, HTTPD_200, resp);
    cJSON_Delete(resp);

    schedule_reboot_ms(500);
    return err;
}

static esp_err_t handle_factory_reset_post(httpd_req_t *req)
{
    esp_err_t reset_err = config_store_reset();
    if (reset_err != ESP_OK) {
        return send_error_json(req, HTTPD_500, "Factory reset failed");
    }

    cJSON *resp = cJSON_CreateObject();
    cJSON_AddBoolToObject(resp, "ok", true);
    cJSON_AddStringToObject(resp, "message", "Factory reset complete, rebooting...");
    esp_err_t err = send_json_response(req, HTTPD_200, resp);
    cJSON_Delete(resp);

    schedule_reboot_ms(500);
    return err;
}

static esp_err_t handle_logs_get(httpd_req_t *req)
{
    char *buf = (char *)heap_caps_malloc(LOG_RING_SIZE + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) {
        buf = (char *)malloc(LOG_RING_SIZE + 1);
    }
    if (!buf) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
        return ESP_FAIL;
    }

    size_t len = log_ring_read(buf, LOG_RING_SIZE + 1);
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_send(req, buf, (ssize_t)len);
    free(buf);
    return err;
}

static esp_err_t handle_logs_clear_post(httpd_req_t *req)
{
    log_ring_clear();
    cJSON *resp = cJSON_CreateObject();
    cJSON_AddBoolToObject(resp, "ok", true);
    esp_err_t err = send_json_response(req, HTTPD_200, resp);
    cJSON_Delete(resp);
    return err;
}

static esp_err_t handle_lora_at_post(httpd_req_t *req)
{
    if (ws_bridge_is_session_open()) {
        return send_error_json(req, "409 Conflict", "Cloud session is currently open");
    }

    usb_host_status_t usb;
    usb_serial_host_get_status(&usb);
    if (!usb.connected) {
        return send_error_json(req, "503 Service Unavailable", "USB LoRa stick not connected");
    }

    if (req->content_len <= 0 || req->content_len > MAX_AT_BODY_LEN) {
        return send_error_json(req, HTTPD_400, "Invalid request body length");
    }

    char *body = calloc(1, (size_t)req->content_len + 1);
    if (!body) {
        return send_error_json(req, HTTPD_500, "Out of memory");
    }

    int received = 0;
    while (received < req->content_len) {
        int ret = httpd_req_recv(req, body + received, (size_t)(req->content_len - received));
        if (ret <= 0) {
            free(body);
            return send_error_json(req, HTTPD_400, "Failed reading body");
        }
        received += ret;
    }

    cJSON *json = cJSON_Parse(body);
    free(body);
    if (!json || !cJSON_IsObject(json)) {
        if (json) {
            cJSON_Delete(json);
        }
        return send_error_json(req, HTTPD_400, "Invalid JSON");
    }

    const cJSON *cmd_item = cJSON_GetObjectItemCaseSensitive(json, "cmd");
    if (!cJSON_IsString(cmd_item) || !cmd_item->valuestring || cmd_item->valuestring[0] == '\0') {
        cJSON_Delete(json);
        return send_error_json(req, HTTPD_400, "Missing or empty cmd");
    }

    size_t cmd_len = strlen(cmd_item->valuestring);
    if (cmd_len > 256) {
        cJSON_Delete(json);
        return send_error_json(req, HTTPD_400, "Command too long");
    }

    bool append_crlf = true;
    const cJSON *crlf_item = cJSON_GetObjectItemCaseSensitive(json, "append_crlf");
    if (crlf_item != NULL && cJSON_IsBool(crlf_item)) {
        append_crlf = cJSON_IsTrue(crlf_item);
    }

    uint32_t wait_ms = 400;
    const cJSON *wait_item = cJSON_GetObjectItemCaseSensitive(json, "wait_ms");
    if (wait_item != NULL && cJSON_IsNumber(wait_item)) {
        if (wait_item->valueint < 50) {
            wait_ms = 50;
        } else if (wait_item->valueint > 2000) {
            wait_ms = 2000;
        } else {
            wait_ms = (uint32_t)wait_item->valueint;
        }
    }

    uint8_t tx_buf[260];
    memcpy(tx_buf, cmd_item->valuestring, cmd_len);
    size_t tx_len = cmd_len;
    if (append_crlf) {
        tx_buf[tx_len++] = '\r';
        tx_buf[tx_len++] = '\n';
    }
    cJSON_Delete(json);

    /* Re-verify cloud session is still closed right before exclusive USB transaction */
    if (ws_bridge_is_session_open()) {
        return send_error_json(req, "409 Conflict", "Cloud session is currently open");
    }

    uint8_t *rx_buf = (uint8_t *)malloc(AT_RX_BUF_SIZE + 1);
    if (!rx_buf) {
        return send_error_json(req, HTTPD_500, "Out of memory");
    }

    size_t rx_len = 0;
    esp_err_t err = usb_serial_host_at_transact(tx_buf, tx_len, rx_buf, AT_RX_BUF_SIZE, &rx_len, wait_ms);
    if (err != ESP_OK) {
        free(rx_buf);
        if (err == ESP_ERR_INVALID_STATE) {
            return send_error_json(req, "503 Service Unavailable", "USB LoRa stick not connected");
        }
        return send_error_json(req, HTTPD_500, "USB AT transaction failed");
    }

    /* Replace embedded NULs so cJSON encodes the full response string safely */
    for (size_t i = 0; i < rx_len; i++) {
        if (rx_buf[i] == '\0') {
            rx_buf[i] = ' ';
        }
    }
    rx_buf[rx_len] = '\0';

    cJSON *resp = cJSON_CreateObject();
    cJSON_AddBoolToObject(resp, "ok", true);
    cJSON_AddStringToObject(resp, "response", (const char *)rx_buf);
    cJSON_AddNumberToObject(resp, "bytes", (double)rx_len);
    free(rx_buf);

    esp_err_t send_err = send_json_response(req, HTTPD_200, resp);
    cJSON_Delete(resp);
    return send_err;
}

esp_err_t web_server_start(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = 80;
    config.stack_size = 8192;
    config.max_uri_handlers = 16;
    config.recv_wait_timeout = 30;
    config.send_wait_timeout = 30;

    httpd_handle_t server = NULL;
    esp_err_t err = httpd_start(&server, &config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start failed: %s", esp_err_to_name(err));
        return err;
    }

    const httpd_uri_t uris[] = {
        { .uri = "/",                  .method = HTTP_GET,  .handler = handle_index_get },
        { .uri = "/api/status",        .method = HTTP_GET,  .handler = handle_status_get },
        { .uri = "/api/config",        .method = HTTP_GET,  .handler = handle_config_get },
        { .uri = "/api/config",        .method = HTTP_POST, .handler = handle_config_post },
        { .uri = "/api/prov/info",     .method = HTTP_GET,  .handler = handle_prov_info_get },
        { .uri = "/api/prov/cmd",      .method = HTTP_POST, .handler = handle_prov_cmd_post },
        { .uri = "/api/ota",           .method = HTTP_POST, .handler = handle_ota_post },
        { .uri = "/api/reboot",        .method = HTTP_POST, .handler = handle_reboot_post },
        { .uri = "/api/factory-reset", .method = HTTP_POST, .handler = handle_factory_reset_post },
        { .uri = "/api/logs",          .method = HTTP_GET,  .handler = handle_logs_get },
        { .uri = "/api/logs/clear",    .method = HTTP_POST, .handler = handle_logs_clear_post },
        { .uri = "/api/lora/at",       .method = HTTP_POST, .handler = handle_lora_at_post },
    };

    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        err = httpd_register_uri_handler(server, &uris[i]);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed registering URI %s: %s", uris[i].uri, esp_err_to_name(err));
            return err;
        }
    }

    ESP_LOGI(TAG, "HTTP server started on port 80");
    return ESP_OK;
}
