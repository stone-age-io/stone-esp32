#include "stone_component.h"

#include "esphome/core/log.h"

#ifdef USE_STONE_ESP32_WEB_CONFIG
#include "stone_web_config.h"
#endif

namespace esphome {
namespace stone_esp32 {

static const char *const TAG = "stone_esp32";

void StoneComponent::setup() {
#ifdef USE_STONE_ESP32_WEB_CONFIG
  this->yaml_ = this->config_;
  stone_detail::scrub(this->yaml_.creds);  // only whether there is one
  this->has_yaml_creds_ = !this->config_.creds.empty();
  this->load_nvs_();

  // The page comes first: it is how an identity that cannot work gets fixed.
  this->web_ = new StoneWebConfig(this);  // NOLINT(cppcoreguidelines-owning-memory)
  this->base_->add_handler(this->web_);
  this->base_->init();

  const char *error;
  if (!stone_config_check(this->config_, &error)) {
    stone_detail::scrub(this->config_.creds);
    this->error_ = error;
    this->state_ = State::UNCONFIGURED;
    ESP_LOGW(TAG, "No identity yet (%s): set it at /stone on the web server", error);
    this->status_set_warning(error);
    return;
  }
#endif
  this->start_thing_();
}

void StoneComponent::start_thing_() {
  this->thing_ = new StoneThing(this->config_);  // copies the config
  this->thing_->restart_after_disconnected_s = this->restart_after_disconnected_s_;
  stone_detail::scrub(this->config_.creds);      // the Thing holds its own copy

  // Registered before start(), as the library requires.
  for (size_t i = 0; i < this->desired_.size(); i++) {
    // false: the loop decides, and echoes what it accepts.
    bool ok = this->thing_->on_desired(this->desired_[i].first.c_str(), [this, i](const char *json) {
      this->queue_({i, false, json == nullptr, json != nullptr ? json : ""});
      return false;
    });
    if (!ok) {
      ESP_LOGE(TAG, "desired \"%s\" is not a twin property name", this->desired_[i].first.c_str());
      this->mark_failed();
      return;
    }
  }
  for (size_t i = 0; i < this->commands_.size(); i++) {
    // The reply goes now, on the client's task: waiting there for the loop
    // would stall the client.
    bool ok = this->thing_->add_command(this->commands_[i].first.c_str(), [this, i](NATSServiceRequest &r) {
      this->queue_({i, true, false, std::string(r.data() != nullptr ? r.data() : "", r.size())});
      r.respond("{}");
    });
    if (!ok) {
      ESP_LOGE(TAG, "command \"%s\": a name is letters, digits, - and _, and not health",
               this->commands_[i].first.c_str());
      this->mark_failed();
      return;
    }
  }

  // start(0) does not wait: setup() must not block. If the network is not up
  // yet, the client keeps trying on its own task, as after any disconnect.
  if (!this->thing_->start(0)) {
    if (this->thing_->nats() == nullptr) {  // the config cannot work
      ESP_LOGE(TAG, "%s", this->thing_->error());
#ifdef USE_STONE_ESP32_WEB_CONFIG
      // Not failed: the page stays up to fix it.
      this->error_ = this->thing_->error();
      this->state_ = State::FAILED;
      this->status_set_error(LOG_STR("the identity cannot work: fix it at /stone"));
#else
      this->mark_failed();
#endif
      return;
    }
    ESP_LOGD(TAG, "Not connected yet (%s): the client keeps trying", this->thing_->error());
  }
#ifdef USE_STONE_ESP32_WEB_CONFIG
  this->state_ = State::RUNNING;
#endif
}

void StoneComponent::loop() {
  std::vector<Pending> run;
  {
    std::lock_guard<std::mutex> guard(this->lock_);
    if (this->pending_.empty()) {
      // Nothing to run: off until queue_() turns it on. A queue_() after the
      // check above still turns it on, at the next pass.
      this->disable_loop();
      return;
    }
    run.swap(this->pending_);
  }
  for (auto &p : run) {
    if (p.command) {
      this->commands_[p.index].second->trigger(p.value);
      continue;
    }
    auto &d = this->desired_[p.index];
    bool accepted = d.second(p.deleted ? nullptr : p.value.c_str());
    // The echo the library would have made: the same prop, the same value.
    // A delete is not echoed, as in the library.
    if (accepted && !p.deleted)
      this->thing_->report(d.first.c_str(), p.value.c_str());
  }
}

void StoneComponent::dump_config() {
  // Never the credential.
  ESP_LOGCONFIG(TAG,
                "Stone Age Thing:\n"
                "  Code: %s\n"
                "  Prefix: %s\n"
                "  Servers: %s\n"
                "  CA: %s",
                this->config_.code.c_str(), this->config_.prefix.c_str(), this->config_.servers.c_str(),
                this->config_.ca.empty() ? "the certificate bundle" : "a PEM certificate");
#ifdef USE_STONE_ESP32_WEB_CONFIG
  static const char *const names[] = {"none", "the YAML", "NVS"};
  ESP_LOGCONFIG(TAG,
                "  Web config: /stone\n"
                "  From: code %s, prefix %s, servers %s, CA %s, credential %s",
                names[(int) this->source_[CODE]], names[(int) this->source_[PREFIX]],
                names[(int) this->source_[SERVERS]], names[(int) this->source_[CA]],
                names[(int) this->source_[CREDS]]);
  if (this->state_ != State::RUNNING)
    ESP_LOGCONFIG(TAG, "  Not started: %s", this->error_);
#endif
  for (auto &d : this->desired_)
    ESP_LOGCONFIG(TAG, "  Desired: %s", d.first.c_str());
  for (auto &c : this->commands_)
    ESP_LOGCONFIG(TAG, "  Command: %s.cmd.%s", this->config_.prefix.c_str(), c.first.c_str());
}

#ifdef USE_STONE_ESP32_WEB_CONFIG

const char *const StoneComponent::FIELD_KEYS[FIELDS] = {"code", "prefix", "servers", "ca", "creds"};

std::string *StoneComponent::field_(Field f) {
  switch (f) {
    case CODE:
      return &this->config_.code;
    case PREFIX:
      return &this->config_.prefix;
    case SERVERS:
      return &this->config_.servers;
    case CA:
      return &this->config_.ca;
    default:
      return &this->config_.creds;
  }
}

void StoneComponent::load_nvs_() {
  for (int f = 0; f < FIELDS; f++)
    this->source_[f] = this->field_((Field) f)->empty() ? Source::NONE : Source::YAML;
  nvs_handle_t h;
  if (nvs_open("stone", NVS_READONLY, &h) != ESP_OK)
    return;  // nothing set at /stone yet
  for (int f = 0; f < FIELDS; f++) {
    std::string value;
    if (stone_detail::get_str(h, FIELD_KEYS[f], value) == ESP_OK && !value.empty()) {
      std::string *field = this->field_((Field) f);
      if (f == CREDS)
        stone_detail::scrub(*field);
      field->swap(value);
      this->source_[f] = Source::NVS;
    }
    stone_detail::scrub(value);  // the YAML's credential, after a swap
  }
  nvs_close(h);
}

bool StoneComponent::web_save_(const bool set[FIELDS], std::string value[FIELDS], bool *changed,
                               const char **error) {
  *changed = false;
  for (int f = 0; f < FIELDS; f++) {
    if (set[f] && value[f].size() >= 4000) {  // NVS's limit for one string
      *error = "a value is too long";
      return false;
    }
  }
  const std::string *yaml[] = {&this->yaml_.code, &this->yaml_.prefix, &this->yaml_.servers, &this->yaml_.ca};

  // What the identity would be after the restart, to check before writing.
  StoneConfig next;
  std::string *next_fields[] = {&next.code, &next.prefix, &next.servers, &next.ca};
  for (int f = 0; f < CREDS; f++) {
    if (!set[f])
      *next_fields[f] = *this->field_((Field) f);
    else
      *next_fields[f] = value[f].empty() ? *yaml[f] : value[f];
  }
  bool new_creds = set[CREDS] && !value[CREDS].empty();
  if (new_creds) {
    next.creds = value[CREDS];
  } else if (this->source_[CREDS] != Source::NONE) {
    // The stored credential stays. It is not in memory any more, and it
    // passed the same check when it was stored, so this stands in for it.
    next.creds = "BEGIN NATS USER JWT BEGIN USER NKEY SEED";
  }
  bool ok = stone_config_check(next, error);
  stone_detail::scrub(next.creds);
  if (!ok)
    return false;

  nvs_handle_t h;
  if (nvs_open("stone", NVS_READWRITE, &h) != ESP_OK) {
    *error = "NVS namespace stone cannot be opened";
    return false;
  }
  for (int f = 0; f < CREDS && ok; f++) {
    if (set[f]) {
      ok = stone_detail::put_str(h, FIELD_KEYS[f], value[f]) == ESP_OK;
      *changed = true;
    }
  }
  if (ok && new_creds) {
    ok = stone_detail::put_str(h, FIELD_KEYS[CREDS], value[CREDS]) == ESP_OK;
    *changed = true;
  }
  if (ok)
    ok = nvs_commit(h) == ESP_OK;
  nvs_close(h);
  if (!ok)
    *error = "NVS namespace stone could not be written";
  return ok;
}

bool StoneComponent::web_forget_(const char **error) {
  nvs_handle_t h;
  esp_err_t err = nvs_open("stone", NVS_READWRITE, &h);
  if (err == ESP_OK) {
    err = nvs_erase_all(h);
    if (err == ESP_OK)
      err = nvs_commit(h);
    nvs_close(h);
  }
  if (err != ESP_OK) {
    *error = "NVS namespace stone could not be erased";
    return false;
  }
  return true;
}

#endif  // USE_STONE_ESP32_WEB_CONFIG

}  // namespace stone_esp32
}  // namespace esphome
