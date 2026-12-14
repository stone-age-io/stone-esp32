#include "stone_component.h"

#include "esphome/core/log.h"

#ifdef USE_STONE_ESP32_WEB_CONFIG
#include <algorithm>

#include "esphome/components/network/util.h"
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
  this->yaml_platform_ = this->platform_;
  this->load_nvs_();

  // The page comes first: it is how an identity that cannot work gets fixed.
  this->web_ = new StoneWebConfig(this);  // NOLINT(cppcoreguidelines-owning-memory)
  this->base_->add_handler(this->web_);
  this->base_->init();

  bool platform = this->platform_mode_();
  // The YAML's credential is not this Thing's: platform mode takes the
  // platform's, or the one it stored after signing in.
  if (platform && this->source_[CREDS] != Source::NVS)
    stone_detail::scrub(this->config_.creds);
  bool has_secret = !this->config_.creds.empty() || (platform && !this->password_.empty());
  const char *error;
  if (!check_(this->config_, this->platform_, this->identity_, has_secret, &error)) {
    stone_detail::scrub(this->config_.creds);
    stone_detail::scrub(this->password_);
    this->error_ = error;
    this->state_ = State::UNCONFIGURED;
    ESP_LOGW(TAG, "No identity yet (%s): set it at /stone on the web server", error);
    this->status_set_warning(error);
    return;
  }
  if (platform && this->config_.creds.empty()) {
    auto *b = new Bootstrap{this, {}, this->config_.code, false};  // NOLINT(cppcoreguidelines-owning-memory)
    b->platform.url = this->platform_;
    b->platform.identity = this->identity_;
    b->platform.password.swap(this->password_);
    this->state_ = State::SIGNING_IN;
    this->status_set_warning("signing in to the platform");
    if (!this->start_sign_in_(b))
      this->status_set_error(LOG_STR("the sign-in task could not be started"));
    return;
  }
  // Signing in again reads the password from NVS when it is needed.
  stone_detail::scrub(this->password_);
#endif
  this->start_thing_();
}

#ifdef USE_STONE_ESP32_WEB_CONFIG
bool StoneComponent::start_sign_in_(Bootstrap *b) {
  this->signing_in_ = true;
  // Not the loop's task: a TLS handshake there would stall every component.
  if (xTaskCreate(bootstrap_task_, "stone_platform", BOOTSTRAP_STACK, b, 5, nullptr) == pdPASS)
    return true;
  stone_detail::scrub(b->platform.password);
  delete b;  // NOLINT(cppcoreguidelines-owning-memory)
  this->signing_in_ = false;
  this->error_ = "the sign-in task could not be started";
  this->state_ = State::FAILED;
  return false;
}

void StoneComponent::auth_refused_(const char *text) {
  if (!this->platform_mode_() || this->signing_in_)
    return;  // nothing to sign in with, or a sign-in is under way
  int64_t now = esp_timer_get_time();
  if (now < this->next_refresh_us_)
    return;
  this->refresh_wait_s_ = this->refresh_wait_s_ == 0 ? 60 : std::min<uint32_t>(this->refresh_wait_s_ * 2, 3600);
  this->next_refresh_us_ = now + (int64_t) this->refresh_wait_s_ * 1000000;

  auto *b = new Bootstrap{this, {}, {}, true};  // NOLINT(cppcoreguidelines-owning-memory)
  {
    std::lock_guard<std::mutex> guard(this->config_lock_);
    b->code = this->config_.code;
  }
  b->platform.url = this->platform_;
  b->platform.identity = this->identity_;
  nvs_handle_t h;
  if (nvs_open("stone", NVS_READONLY, &h) == ESP_OK) {
    stone_detail::get_str(h, FIELD_KEYS[PASSWORD], b->platform.password);
    nvs_close(h);
  }
  if (b->platform.password.empty()) {
    ESP_LOGE(TAG, "The server refused the credential (%s), and no password is stored to sign in again", text);
    delete b;  // NOLINT(cppcoreguidelines-owning-memory)
    return;
  }
  ESP_LOGW(TAG, "The server refused the credential (%s): signing in again", text);
  this->error_ = "the NATS server refused the credential";
  this->state_ = State::SIGNING_IN;
  this->start_sign_in_(b);
}

void StoneComponent::bootstrap_task_(void *arg) {
  auto *b = static_cast<Bootstrap *>(arg);
  StoneComponent *p = b->parent;
  uint32_t wait_s = 5;
  for (;;) {
    while (!network::is_connected())
      vTaskDelay(pdMS_TO_TICKS(500));
    ESP_LOGI(TAG, "Signing in to %s as %s", b->platform.url.c_str(), b->platform.identity.c_str());
    StoneConfig out;
    out.code = b->code;
    const char *error = nullptr;
    bool transient = false;
    if (stone_platform_bootstrap(b->platform, &out, &error, &transient)) {
      nvs_handle_t h;
      bool ok = nvs_open("stone", NVS_READWRITE, &h) == ESP_OK;
      if (ok) {
        ok = stone_detail::put_str(h, "code", out.code) == ESP_OK &&
             stone_detail::put_str(h, "creds", out.creds) == ESP_OK && nvs_commit(h) == ESP_OK;
        nvs_close(h);
      }
      if (ok && b->refresh) {
        // The client's next attempt uses it.
        ok = p->thing_->set_creds(out.creds);
        stone_detail::scrub(out.creds);
        if (ok) {
          ESP_LOGI(TAG, "Signed in again: Thing %s has a new credential", out.code.c_str());
          p->error_ = "";
          p->state_ = State::RUNNING;
          break;
        }
      } else if (ok) {
        {
          std::lock_guard<std::mutex> guard(p->config_lock_);
          p->config_.code = out.code;
          p->config_.creds.swap(out.creds);
          p->source_[CODE] = p->source_[CREDS] = Source::NVS;
        }
        ESP_LOGI(TAG, "Signed in: Thing %s has its credential", out.code.c_str());
        p->bootstrapped_ = true;
        p->enable_loop_soon_any_context();
        break;
      }
      error = "the credential could not be stored in NVS";
      transient = false;
    }
    stone_detail::scrub(out.creds);
    p->error_ = error;
    if (!transient) {
      ESP_LOGE(TAG, "Not signed in: %s. Fix it at /stone", error);
      if (b->refresh) {
        // The server refuses the stored credential and the platform will not
        // give another. Retrying either only hammers both: erase the dead
        // credential, so the next start signs in from scratch, and stop the
        // client and its watchdog until somebody fixes it at /stone.
        nvs_handle_t h;
        if (nvs_open("stone", NVS_READWRITE, &h) == ESP_OK) {
          stone_detail::put_str(h, FIELD_KEYS[CREDS], "");
          nvs_commit(h);
          nvs_close(h);
        }
        p->source_[CREDS] = Source::NONE;
        p->thing_->restart_after_disconnected_s = 0;
        if (p->thing_->nats() != nullptr)
          p->thing_->nats()->disconnect();
      }
      p->state_ = State::FAILED;
      p->enable_loop_soon_any_context();  // loop() sets the status
      break;
    }
    ESP_LOGW(TAG, "Not signed in: %s. Trying again in %us", error, (unsigned) wait_s);
    p->retry_s_ = wait_s;
    vTaskDelay(pdMS_TO_TICKS(wait_s * 1000));
    p->retry_s_ = 0;
    wait_s = std::min<uint32_t>(wait_s * 2, 300);
  }
  ESP_LOGD(TAG, "Sign-in task: %u bytes of stack to spare", (unsigned) uxTaskGetStackHighWaterMark(nullptr));
  stone_detail::scrub(b->platform.password);
  delete b;  // NOLINT(cppcoreguidelines-owning-memory)
  p->signing_in_ = false;
  vTaskDelete(nullptr);
}
#endif

void StoneComponent::start_thing_() {
  this->thing_ = new StoneThing(this->config_);  // copies the config
  this->thing_->restart_after_disconnected_s = this->restart_after_disconnected_s_;
  stone_detail::scrub(this->config_.creds);      // the Thing holds its own copy
#ifdef USE_STONE_ESP32_WEB_CONFIG
  if (this->platform_mode_()) {
    this->thing_->on_auth_refused = [this](const char *text) { this->auth_refused_(text); };
    this->thing_->on_connect = [this]() { this->refresh_wait_s_ = 0; this->next_refresh_us_ = 0; };
  }
#endif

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
      this->status_clear_warning();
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
#ifdef USE_STONE_ESP32_WEB_CONFIG
  // The sign-in task's outcome. Component state is the loop's to change.
  if (this->bootstrapped_.exchange(false)) {
    this->status_clear_warning();
    this->start_thing_();
  } else if (this->state_ == State::FAILED && !this->status_has_error()) {
    this->status_clear_warning();
    this->status_set_error(LOG_STR("the platform refused to sign in: see /stone"));
  }
#endif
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

std::string StoneComponent::code() {
#ifdef USE_STONE_ESP32_WEB_CONFIG
  std::lock_guard<std::mutex> guard(this->config_lock_);  // the sign-in task sets the code
#endif
  return this->config_.code;
}

std::string StoneComponent::credential_source() {
#ifdef USE_STONE_ESP32_WEB_CONFIG
  if (this->platform_mode_())
    return this->platform_;
#endif
  return ".creds file";
}

std::string StoneComponent::status_text() {
  if (this->is_failed())
    return "Stopped: the YAML's desired or commands are not valid";
  std::string code = this->code();
  if (code.empty())
    code = "(no code)";
#ifdef USE_STONE_ESP32_WEB_CONFIG
  State state = this->state_;
  std::string error = state == State::RUNNING ? "" : this->error_.load();
  switch (state) {
    case State::STARTING:
      return "Starting";
    case State::UNCONFIGURED:
      return "Not set up: open Stone Age settings";
    case State::FAILED:
      return "Stopped: " + error;
    case State::SIGNING_IN: {
      std::string out = "Signing in to the platform";
      if (!error.empty()) {
        out += " (" + error;
        uint32_t retry = this->retry_s_;
        if (retry > 0)
          out += "; again in " + std::to_string(retry) + " s";
        out += ")";
      }
      return out;
    }
    case State::RUNNING:
      break;
  }
#endif
  if (this->thing_ == nullptr)
    return "Starting";
  return (this->is_connected() ? "Connected as " : "Connecting as ") + code;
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
  if (this->platform_mode_())
    ESP_LOGCONFIG(TAG, "  Platform: %s, as %s", this->platform_.c_str(), this->identity_.c_str());
  else if (!this->platform_.empty())
    ESP_LOGCONFIG(TAG, "  Platform URL: %s (manual mode: no email set)", this->platform_.c_str());
  if (this->state_ == State::SIGNING_IN)
    ESP_LOGCONFIG(TAG, "  Signing in to the platform");
  else if (this->state_ != State::RUNNING)
    ESP_LOGCONFIG(TAG, "  Not started: %s", this->error_.load());
#endif
  for (auto &d : this->desired_)
    ESP_LOGCONFIG(TAG, "  Desired: %s", d.first.c_str());
  for (auto &c : this->commands_)
    ESP_LOGCONFIG(TAG, "  Command: %s.cmd.%s", this->config_.prefix.c_str(), c.first.c_str());
}

#ifdef USE_STONE_ESP32_WEB_CONFIG

const char *const StoneComponent::FIELD_KEYS[FIELDS] = {"code",     "prefix", "servers", "ca",
                                                         "platform", "identity", "creds", "password"};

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
    case PLATFORM:
      return &this->platform_;
    case IDENTITY:
      return &this->identity_;
    case CREDS:
      return &this->config_.creds;
    default:
      return &this->password_;
  }
}

bool StoneComponent::check_(StoneConfig next, const std::string &platform, const std::string &identity,
                            bool has_secret, const char **error) {
  if (!identity.empty()) {
    if (platform.empty()) {
      *error = "the platform URL is missing";
      return false;
    }
    if (platform.compare(0, 8, "https://") != 0 || platform.size() <= 8) {
      *error = "the platform URL must start https://";
      return false;
    }
    if (!has_secret) {
      *error = "the Thing's password is missing";
      return false;
    }
    if (next.code.empty())
      next.code = "S";  // the platform's, at sign-in
  }
  // A stored secret is not in memory any more, and it passed this check
  // when it was stored, so this stands in for it.
  if (has_secret && next.creds.empty())
    next.creds = "BEGIN NATS USER JWT BEGIN USER NKEY SEED";
  bool ok = stone_config_check(next, error);
  stone_detail::scrub(next.creds);
  return ok;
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
      if (secret_(f))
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
  static const std::string none;
  const std::string *yaml[CREDS] = {&this->yaml_.code, &this->yaml_.prefix, &this->yaml_.servers,
                                    &this->yaml_.ca,   &this->yaml_platform_, &none};

  // What the settings would be after the restart, to check before writing.
  std::string next[CREDS];
  bool differs[CREDS] = {};
  {
    std::lock_guard<std::mutex> guard(this->config_lock_);  // the sign-in task sets the code
    for (int f = 0; f < CREDS; f++) {
      const std::string &now = *this->field_((Field) f);
      next[f] = !set[f] ? now : (value[f].empty() ? *yaml[f] : value[f]);
      differs[f] = next[f] != now;
    }
  }
  bool platform = !next[IDENTITY].empty();
  bool new_creds = set[CREDS] && !value[CREDS].empty();
  bool new_password = set[PASSWORD] && !value[PASSWORD].empty();
  if (platform && new_creds) {
    *error = "in platform mode the platform gives the credential";
    return false;
  }
  if (!platform && new_password) {
    *error = "a password needs the Thing's email";
    return false;
  }
  bool has_secret = platform ? new_password || this->source_[PASSWORD] == Source::NVS
                             : new_creds || this->source_[CREDS] != Source::NONE;
  StoneConfig c;
  c.code = next[CODE];
  c.prefix = next[PREFIX];
  c.servers = next[SERVERS];
  c.ca = next[CA];
  if (!check_(c, next[PLATFORM], next[IDENTITY], has_secret, error))
    return false;

  // Platform mode signs in again when what it signs in with, or the code it
  // checks, changed: the stored credential goes. The seed stays, and the
  // sign-in uses it if the platform has its key. Manual mode keeps no password.
  bool sign_in_again = platform && (new_password || differs[CODE] || differs[PLATFORM] || differs[IDENTITY]);
  bool drop_creds = sign_in_again && this->source_[CREDS] == Source::NVS;
  bool drop_password = !platform && this->source_[PASSWORD] == Source::NVS;

  nvs_handle_t h;
  if (nvs_open("stone", NVS_READWRITE, &h) != ESP_OK) {
    *error = "NVS namespace stone cannot be opened";
    return false;
  }
  bool ok = true;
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
  if (ok && new_password) {
    ok = stone_detail::put_str(h, FIELD_KEYS[PASSWORD], value[PASSWORD]) == ESP_OK;
    *changed = true;
  }
  if (ok && drop_creds) {
    ok = stone_detail::put_str(h, FIELD_KEYS[CREDS], "") == ESP_OK;
    *changed = true;
  }
  if (ok && drop_password) {
    ok = stone_detail::put_str(h, FIELD_KEYS[PASSWORD], "") == ESP_OK;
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
