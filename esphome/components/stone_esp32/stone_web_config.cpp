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
#state{margin:0 0 1.5rem;color:#52525b}
#state b{color:#18181b}
label{display:block;font-weight:600;margin-top:1rem}
small{display:block;font-weight:400;color:#71717a;margin:.15rem 0 .35rem}
input,textarea{box-sizing:border-box;width:100%;font:inherit;font-size:.9rem;padding:.45rem .55rem;border:1px solid #d4d4d8;border-radius:6px;background:#fff}
textarea{font-family:ui-monospace,monospace;font-size:.75rem}
.row{display:flex;gap:.5rem;margin-top:1.5rem;flex-wrap:wrap}
button{font:inherit;padding:.5rem 1rem;border-radius:6px;border:1px solid #18181b;background:#18181b;color:#fff;cursor:pointer}
button.quiet{background:#fff;color:#18181b;border-color:#d4d4d8}
button:disabled{opacity:.5;cursor:default}
#msg{min-height:1.5rem;margin-top:1rem}
.bad{color:#b91c1c}
a{color:inherit}
</style></head><body><main>
<h1>Stone Age Thing</h1>
<p id="state">Reading the settings&hellip;</p>
<form id="f">
<label>Code<small id="s-code"></small><input name="code" autocomplete="off" spellcheck="false"></label>
<label>Subject prefix<small id="s-prefix"></small><input name="prefix" autocomplete="off" spellcheck="false"></label>
<label>Servers<small id="s-servers"></small><input name="servers" autocomplete="off" spellcheck="false"></label>
<label>CA certificate<small id="s-ca"></small><textarea name="ca" rows="3" spellcheck="false"></textarea></label>
<label>Credential<small id="s-creds"></small><textarea name="creds" rows="3" spellcheck="false" autocomplete="off"></textarea></label>
<input type="file" id="file" accept=".creds,text/plain">
<div class="row"><button id="save">Save and restart</button>
<button type="button" class="quiet" id="forget">Forget saved settings</button></div>
</form>
<p id="msg"></p>
<p><a href="/">Back to the device</a></p>
<script>
const $=s=>document.querySelector(s),F=["code","prefix","servers","ca"],pem=k=>k=="ca"||k=="creds";
let cur;
const norm=(k,v)=>{v=(v||"").trim();return pem(k)&&v?v+"\n":v};
const note=(t,bad)=>{const m=$("#msg");m.textContent=t;m.className=bad?"bad":""};
const from={nvs:"Set on this page.",yaml:"From the YAML.",none:"Not set."};
async function load(){
  const r=await fetch("/stone/config");if(!r.ok)throw new Error("HTTP "+r.status);
  cur=await r.json();
  for(const k of F){
    const e=$(`[name=${k}]`);e.value=cur[k];
    e.placeholder=cur.yaml[k]||(k=="ca"?"Empty: the certificate bundle checks the server":"");
    let s=from[cur.source[k]];
    if(cur.source[k]=="nvs")s+=cur.yaml[k]?" Empty it to go back to the YAML's.":"";
    $("#s-"+k).textContent=s;
  }
  $("#s-creds").textContent=from[cur.source.creds]+" Never shown. Paste or load a .creds file to replace it.";
  $("[name=creds]").placeholder=cur.source.creds=="none"?"-----BEGIN NATS USER JWT-----":"Leave empty to keep it";
  const st={running:cur.connected?"connected":"connecting",unconfigured:"not configured",failed:"cannot start",starting:"starting"}[cur.state];
  $("#state").innerHTML="";
  $("#state").append("Thing ",Object.assign(document.createElement("b"),{textContent:cur.code||"(no code)"}),": "+st+(cur.error?" ("+cur.error+")":"")+".");
}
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
$("#file").onchange=async e=>{const f=e.target.files[0];if(f)$("[name=creds]").value=await f.text()};
$("#f").onsubmit=async e=>{
  e.preventDefault();const b={};
  for(const k of F){const v=norm(k,$(`[name=${k}]`).value);if(v!=norm(k,cur[k]))b[k]=v}
  const c=norm("creds",$("[name=creds]").value);if(c)b.creds=c;
  if(!Object.keys(b).length){note("Nothing changed.");return}
  try{const j=await post("/stone/config",b);
    if(j.restart)done("Saved. The device is restarting with the new settings...");else note("Nothing changed.")}
  catch(x){note(x.message,true)}
};
$("#forget").onclick=async()=>{
  if(!confirm("Forget everything saved on this page, the credential included, and restart on the YAML's settings?"))return;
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
  static const char *const states[] = {"starting", "unconfigured", "failed", "running"};
  StoneComponent *p = this->parent_;
  State state = p->state_;

  cJSON *json = cJSON_CreateObject();
  cJSON *yaml = cJSON_AddObjectToObject(json, "yaml");
  cJSON *source = cJSON_AddObjectToObject(json, "source");
  const std::string *yaml_fields[] = {&p->yaml_.code, &p->yaml_.prefix, &p->yaml_.servers, &p->yaml_.ca};
  for (int f = 0; f < StoneComponent::CREDS; f++) {
    cJSON_AddStringToObject(json, StoneComponent::FIELD_KEYS[f], p->field_((StoneComponent::Field) f)->c_str());
    cJSON_AddStringToObject(yaml, StoneComponent::FIELD_KEYS[f], yaml_fields[f]->c_str());
  }
  for (int f = 0; f < StoneComponent::FIELDS; f++)
    cJSON_AddStringToObject(source, StoneComponent::FIELD_KEYS[f], sources[(int) p->source_[f]]);
  if (p->is_failed()) {  // the YAML's desired or commands: the page cannot fix those
    cJSON_AddStringToObject(json, "state", "failed");
    cJSON_AddStringToObject(json, "error", "the YAML's desired or commands are not valid: see the log");
  } else {
    cJSON_AddStringToObject(json, "state", states[(int) state]);
    cJSON_AddStringToObject(json, "error", state == State::RUNNING ? "" : p->error_);
  }
  cJSON_AddBoolToObject(json, "connected", p->is_connected());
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
  // cJSON's copy of the credential, before it goes.
  cJSON *creds = cJSON_GetObjectItemCaseSensitive(json, StoneComponent::FIELD_KEYS[StoneComponent::CREDS]);
  if (cJSON_IsString(creds))
    NATSUtil::secure_zero(creds->valuestring, strlen(creds->valuestring));
  cJSON_Delete(json);

  bool changed = false;
  if (error == nullptr && !this->parent_->web_save_(set, value, &changed, &error))
    ESP_LOGW(TAG, "Not saved: %s", error);
  stone_detail::scrub(value[StoneComponent::CREDS]);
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
