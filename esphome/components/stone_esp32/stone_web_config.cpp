#include "stone_web_config.h"
#ifdef USE_STONE_ESP32_WEB_CONFIG

#include "cJSON.h"
#include "esphome/core/application.h"
#include "esphome/core/log.h"

namespace esphome {
namespace stone_esp32 {

static const char *const TAG = "stone_esp32.web";

// Larger than a .creds file and a CA together, with room to spare.
static const size_t MAX_BODY = 8192;

// The page. Self-contained: a device on a network with no way out still
// serves it whole.
static const char PAGE[] = R"html(<!DOCTYPE html>
<html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Stone Age Thing</title>
<style>
body{font-family:system-ui,sans-serif;margin:0;background:#f4f4f5;color:#18181b}
main{max-width:40rem;margin:2rem auto;padding:0 1rem}
h1{font-size:1.4rem;margin:0 0 .25rem}
#state{margin:0 0 1.5rem;padding:.6rem .8rem;border:1px solid #d4d4d8;border-left-width:4px;border-radius:6px;background:#fff}
#state.ok{border-color:#16a34a;background:#f0fdf4}
#state.wait{border-color:#d97706;background:#fffbeb}
#state.err{border-color:#b91c1c;background:#fef2f2}
.top{margin:0 0 1rem}
.top a{text-decoration:none;color:#52525b}
details{margin-top:1.25rem}
summary{cursor:pointer;font-weight:600}
label{display:block;font-weight:600;margin-top:1rem}
small{display:block;font-weight:400;color:#71717a;margin:.15rem 0 .35rem}
input,textarea{box-sizing:border-box;width:100%;font:inherit;font-size:.9rem;padding:.45rem .55rem;border:1px solid #d4d4d8;border-radius:6px;background:#fff}
textarea{font-family:ui-monospace,monospace;font-size:.75rem}
fieldset{border:0;padding:0;margin:0;display:flex;gap:.4rem;flex-wrap:wrap}
legend{font-weight:600;margin-bottom:.4rem;padding:0}
.opt{margin:0;font-weight:400;display:flex;gap:.4rem;align-items:center;border:1px solid #d4d4d8;border-radius:6px;padding:.4rem .7rem;background:#fff;cursor:pointer}
.opt input{width:auto;margin:0}
.opt:has(input:checked){border-color:#18181b}
.row{display:flex;gap:.5rem;margin-top:1.5rem;flex-wrap:wrap}
button{font:inherit;padding:.5rem 1rem;border-radius:6px;border:1px solid #18181b;background:#18181b;color:#fff;cursor:pointer}
button.quiet{background:#fff;color:#18181b;border-color:#d4d4d8}
button:disabled{opacity:.5;cursor:default}
#msg{min-height:1.5rem;margin-top:1rem}
.bad{color:#b91c1c}
[hidden]{display:none}
a{color:inherit}
</style></head><body><main>
<p class="top"><a href="/">&larr; Device</a></p>
<h1>Stone Age settings</h1>
<p id="state">Reading the settings&hellip;</p>
<form id="f">
<fieldset><legend>The credential comes from</legend>
<label class="opt"><input type="radio" name="mode" value="platform">The Stone Age platform</label>
<label class="opt"><input type="radio" name="mode" value="manual">A .creds file</label>
</fieldset>
<div id="p">
<label>Platform URL<small id="s-platform"></small><input name="platform" autocomplete="off" spellcheck="false" placeholder="https://platform.example.com"></label>
<label>The Thing's email<small>Its login on the platform.</small><input name="identity" autocomplete="off" spellcheck="false"></label>
<label>The Thing's password<small id="s-password"></small><input name="password" type="password" autocomplete="new-password"></label>
</div>
<label>Code<small id="s-code"></small><input name="code" autocomplete="off" spellcheck="false"></label>
<label>Subject prefix<small id="s-prefix"></small><input name="prefix" autocomplete="off" spellcheck="false"></label>
<details id="adv"><summary>Advanced</summary>
<label>Servers<small id="s-servers"></small><input name="servers" autocomplete="off" spellcheck="false"></label>
<label>CA certificate<small id="s-ca"></small><textarea name="ca" rows="3" spellcheck="false"></textarea></label>
</details>
<div id="m">
<label>Credential<small id="s-creds"></small><textarea name="creds" rows="3" spellcheck="false" autocomplete="off"></textarea></label>
<input type="file" id="file" accept=".creds,text/plain">
</div>
<div class="row"><button id="save">Save and restart</button>
<button type="button" class="quiet" id="forget">Forget saved settings</button></div>
</form>
<p id="msg"></p>
<script>
const $=s=>document.querySelector(s),F=["code","prefix","servers","ca"],P=["platform","identity"],pem=k=>k=="ca"||k=="creds";
let cur;
const norm=(k,v)=>{v=(v||"").trim();return pem(k)&&v?v+"\n":v};
const note=(t,bad)=>{const m=$("#msg");m.textContent=t;m.className=bad?"bad":""};
const from={nvs:"Set on this page.",yaml:"From the YAML.",none:"Not set."};
const mode=()=>$("[name=mode]:checked").value;
function show(){const p=mode()=="platform";$("#p").hidden=!p;$("#m").hidden=p;
  $("#s-code").textContent=from[cur.source.code]+(p?" Empty takes the code of the Thing that signs in; set, it must match.":"")}
async function load(){
  const r=await fetch("/stone/config");if(!r.ok)throw new Error("HTTP "+r.status);
  cur=await r.json();
  for(const k of F.concat(P)){
    const e=$(`[name=${k}]`);e.value=cur[k];
    if(k!="identity"&&k!="platform")e.placeholder=cur.yaml[k]||(k=="ca"?"Empty: the certificate bundle checks the server":"");
    const s=$("#s-"+k);if(!s)continue;
    s.textContent=from[cur.source[k]]+(cur.source[k]=="nvs"&&cur.yaml[k]?" Empty it to go back to the YAML's.":"");
  }
  if(cur.yaml.platform)$("[name=platform]").placeholder=cur.yaml.platform;
  $(`[name=mode][value=${cur.mode}]`).checked=true;
  $("#s-creds").textContent=from[cur.source.creds]+" Never shown. Paste or load a .creds file to replace it.";
  $("[name=creds]").placeholder=cur.source.creds=="none"?"-----BEGIN NATS USER JWT-----":"Leave empty to keep it";
  $("#s-password").textContent=cur.source.password=="nvs"?"Stored, never shown. Leave empty to keep it.":"Printed once, when the Thing was made.";
  show();
  // Advanced open when it holds something set here, so nothing set is hidden.
  if(cur.source.servers=="nvs"||cur.source.ca=="nvs")$("#adv").open=true;
  banner(cur);
}
// The same words as the device page's Stone Age line.
function banner(c){
  const e=$("#state");e.textContent=c.status;
  e.className=c.connected?"ok":c.state=="failed"?"err":c.state=="unconfigured"?"":"wait";
}
// The state line follows the device; the fields keep what is being typed.
setInterval(async()=>{try{const r=await fetch("/stone/config");if(r.ok)banner(await r.json())}catch(x){}},5000);
function done(t){
  note(t);document.querySelectorAll("input,textarea,button").forEach(e=>e.disabled=true);
  setTimeout(()=>location.reload(),10000);
}
async function post(path,body){
  const r=await fetch(path,{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify(body)});
  const j=await r.json().catch(()=>({error:"HTTP "+r.status}));
  if(!r.ok)throw new Error(j.error||"HTTP "+r.status);
  return j;
}
document.querySelectorAll("[name=mode]").forEach(e=>e.onchange=show);
$("#file").onchange=async e=>{const f=e.target.files[0];if(f)$("[name=creds]").value=await f.text()};
$("#f").onsubmit=async e=>{
  e.preventDefault();const b={},p=mode()=="platform";
  for(const k of F){const v=norm(k,$(`[name=${k}]`).value);if(v!=norm(k,cur[k]))b[k]=v}
  if(p){
    for(const k of P){const v=norm(k,$(`[name=${k}]`).value);if(v!=norm(k,cur[k]))b[k]=v}
    const w=$("[name=password]").value;if(w)b.password=w;
  }else{
    if(cur.identity)b.identity="";
    const c=norm("creds",$("[name=creds]").value);if(c)b.creds=c;
  }
  if(!Object.keys(b).length){note("Nothing changed.");return}
  try{const j=await post("/stone/config",b);
    if(j.restart)done(p?"Saved. The device is restarting, then signs in to the platform...":"Saved. The device is restarting with the new settings...");else note("Nothing changed.")}
  catch(x){note(x.message,true)}
};
$("#forget").onclick=async()=>{
  if(!confirm("Forget everything saved on this page and restart on the YAML's settings? That includes the credential, the password, and this device's own NATS key. If the platform has that key enrolled, an owner must revoke it there before this device can enroll a new one."))return;
  try{await post("/stone/forget",{});done("Forgotten. The device is restarting on the YAML's settings...")}
  catch(x){note(x.message,true)}
};
load().catch(x=>note("Could not read the settings: "+x.message,true));
</script>
</main></body></html>
)html";

static void send_json(AsyncWebServerRequest *request, int code, cJSON *json) {
  char *text = cJSON_PrintUnformatted(json);
  cJSON_Delete(json);
  request->send(code, "application/json", text != nullptr ? text : "{}");
  cJSON_free(text);
}

static void send_error(AsyncWebServerRequest *request, int code, const char *error) {
  cJSON *json = cJSON_CreateObject();
  cJSON_AddStringToObject(json, "error", error);
  send_json(request, code, json);
}

bool StoneWebConfig::canHandle(AsyncWebServerRequest *request) const {
  char buf[AsyncWebServerRequest::URL_BUF_SIZE];
  StringRef url = request->url_to(buf);
  if (request->method() == HTTP_GET)
    return url == "/stone" || url == "/stone/config";
  if (request->method() == HTTP_POST)
    return url == "/stone/config" || url == "/stone/forget";
  return false;
}

void StoneWebConfig::handleBody(AsyncWebServerRequest *request, uint8_t *data, size_t len, size_t index,
                                size_t total) {
  if (index == 0) {  // a new request: whatever is left is from one that broke off
    stone_detail::scrub(this->body_);
    if (total <= MAX_BODY)
      this->body_.reserve(total);
  }
  if (total <= MAX_BODY)
    this->body_.append(reinterpret_cast<const char *>(data), len);
}

void StoneWebConfig::handleRequest(AsyncWebServerRequest *request) {
  char buf[AsyncWebServerRequest::URL_BUF_SIZE];
  StringRef url = request->url_to(buf);
  if (request->method() == HTTP_GET) {
    if (url == "/stone")
      request->send(200, "text/html", PAGE);
    else
      this->send_config_(request);
    return;
  }
  // A body that is not this request's length is left from one that broke
  // off, or there is none: a form post or no Content-Type never reaches
  // handleBody().
  if (this->body_.size() != request->contentLength())
    stone_detail::scrub(this->body_);
  if (request->contentLength() > MAX_BODY)
    send_error(request, 413, "the request is too large");
  else if (url == "/stone/config")
    this->save_(request);
  else
    this->forget_(request);
  stone_detail::scrub(this->body_);  // it can hold the credential
}

void StoneWebConfig::send_config_(AsyncWebServerRequest *request) {
  using State = StoneComponent::State;
  static const char *const sources[] = {"none", "yaml", "nvs"};
  static const char *const states[] = {"starting", "unconfigured", "failed", "running", "signing_in"};
  StoneComponent *p = this->parent_;
  State state = p->state_;

  cJSON *json = cJSON_CreateObject();
  cJSON *yaml = cJSON_AddObjectToObject(json, "yaml");
  cJSON *source = cJSON_AddObjectToObject(json, "source");
  const std::string *yaml_fields[] = {&p->yaml_.code, &p->yaml_.prefix,       &p->yaml_.servers,
                                      &p->yaml_.ca,   &p->yaml_platform_};
  {
    std::lock_guard<std::mutex> guard(p->config_lock_);  // the sign-in task sets the code
    for (int f = 0; f < StoneComponent::CREDS; f++) {
      cJSON_AddStringToObject(json, StoneComponent::FIELD_KEYS[f], p->field_((StoneComponent::Field) f)->c_str());
      cJSON_AddStringToObject(yaml, StoneComponent::FIELD_KEYS[f],
                              f < StoneComponent::IDENTITY ? yaml_fields[f]->c_str() : "");
    }
  }
  cJSON_AddStringToObject(json, "mode", p->platform_mode_() ? "platform" : "manual");
  cJSON_AddNumberToObject(json, "retry", state == State::SIGNING_IN ? p->retry_s_.load() : 0);
  for (int f = 0; f < StoneComponent::FIELDS; f++)
    cJSON_AddStringToObject(source, StoneComponent::FIELD_KEYS[f], sources[(int) p->source_[f]]);
  if (p->is_failed()) {  // the YAML's desired or commands: the page cannot fix those
    cJSON_AddStringToObject(json, "state", "failed");
    cJSON_AddStringToObject(json, "error", "the YAML's desired or commands are not valid: see the log");
  } else {
    cJSON_AddStringToObject(json, "state", states[(int) state]);
    cJSON_AddStringToObject(json, "error", state == State::RUNNING ? "" : p->error_.load());
  }
  cJSON_AddBoolToObject(json, "connected", p->is_connected());
  cJSON_AddStringToObject(json, "status", p->status_text().c_str());
  send_json(request, 200, json);
}

void StoneWebConfig::save_(AsyncWebServerRequest *request) {
  cJSON *json = cJSON_ParseWithLength(this->body_.data(), this->body_.size());
  if (!cJSON_IsObject(json)) {
    cJSON_Delete(json);
    send_error(request, 400, "send a JSON object");
    return;
  }
  bool set[StoneComponent::FIELDS] = {};
  std::string value[StoneComponent::FIELDS];
  const char *error = nullptr;
  for (int f = 0; f < StoneComponent::FIELDS && error == nullptr; f++) {
    cJSON *item = cJSON_GetObjectItemCaseSensitive(json, StoneComponent::FIELD_KEYS[f]);
    if (item == nullptr)
      continue;
    if (!cJSON_IsString(item)) {
      error = "every field is a string";
      break;
    }
    set[f] = true;
    value[f] = item->valuestring;
  }
  // cJSON's copies of the secrets, before they go.
  for (int f = StoneComponent::CREDS; f < StoneComponent::FIELDS; f++) {
    cJSON *secret = cJSON_GetObjectItemCaseSensitive(json, StoneComponent::FIELD_KEYS[f]);
    if (cJSON_IsString(secret))
      NATSUtil::secure_zero(secret->valuestring, strlen(secret->valuestring));
  }
  cJSON_Delete(json);

  bool changed = false;
  if (error == nullptr && !this->parent_->web_save_(set, value, &changed, &error))
    ESP_LOGW(TAG, "Not saved: %s", error);
  stone_detail::scrub(value[StoneComponent::CREDS]);
  stone_detail::scrub(value[StoneComponent::PASSWORD]);
  if (error != nullptr) {
    send_error(request, 400, error);
    return;
  }
  if (changed) {
    ESP_LOGI(TAG, "Identity saved: restarting");
    this->restart_soon_();
  }
  cJSON *reply = cJSON_CreateObject();
  cJSON_AddBoolToObject(reply, "restart", changed);
  send_json(request, 200, reply);
}

void StoneWebConfig::forget_(AsyncWebServerRequest *request) {
  const char *error;
  if (!this->parent_->web_forget_(&error)) {
    send_error(request, 500, error);
    return;
  }
  ESP_LOGI(TAG, "Saved identity forgotten: restarting");
  this->restart_soon_();
  cJSON *reply = cJSON_CreateObject();
  cJSON_AddBoolToObject(reply, "restart", true);
  send_json(request, 200, reply);
}

void StoneWebConfig::restart_soon_() {
  // Late enough for the reply to leave. Keyed to this handler, not to the
  // component, whose timers stop if it has failed.
  App.scheduler.set_timeout(this, 1000, []() { App.safe_reboot(); });
}

}  // namespace stone_esp32
}  // namespace esphome

#endif  // USE_STONE_ESP32_WEB_CONFIG
