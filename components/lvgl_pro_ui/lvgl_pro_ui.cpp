#include "lvgl_pro_ui.h"

#include <cmath>
#include <cstdlib>

#include "esphome/core/log.h"

namespace esphome::lvgl_pro_ui {

static const char *const TAG = "lvgl_pro_ui";

static std::string format_number(float value, int decimals) {
  char buf[32];
  snprintf(buf, sizeof(buf), "%.*f", decimals, value);
  return buf;
}

void Subject::setup() {
  if (this->get_() == nullptr)
    return;
  // An observer is notified once right away when it is added; ready_ skips that.
  lv_subject_add_observer(this->get_(), observer_cb_, this);
  this->ready_ = true;
  for (auto &sync : this->syncs_)
    sync();
}

void Subject::observer_cb_(lv_observer_t *observer, lv_subject_t *subject) {
  auto *self = static_cast<Subject *>(lv_observer_get_user_data(observer));
  if (!self->ready_ || self->writing_)
    return;
  self->ui_callbacks_.call();
}

void Subject::set_int(int32_t value) {
  auto *subject = this->get_();
  if (subject == nullptr)
    return;
  if (subject->type != LV_SUBJECT_TYPE_INT) {
    this->set_number(value);
    return;
  }
  if (lv_subject_get_int(subject) == value)
    return;
  this->writing_ = true;
  lv_subject_set_int(subject, value);
  this->writing_ = false;
}

void Subject::set_float(float value) { this->set_number(value); }

void Subject::set_string(const std::string &value) {
  auto *subject = this->get_();
  if (subject == nullptr)
    return;
  if (subject->type != LV_SUBJECT_TYPE_STRING) {
    this->set_text(value);
    return;
  }
  // Skip unchanged values, so a periodic update doesn't redraw the UI.
  if (value == lv_subject_get_string(subject))
    return;
  this->writing_ = true;
  lv_subject_set_string(subject, value.c_str());
  this->writing_ = false;
}

void Subject::set_number(float value) {
  auto *subject = this->get_();
  if (subject == nullptr || std::isnan(value))
    return;
  if (subject->type == LV_SUBJECT_TYPE_INT) {
    this->set_int(static_cast<int32_t>(lroundf(value)));
    return;
  }
  if (subject->type == LV_SUBJECT_TYPE_STRING) {
    this->set_string(format_number(value, 0));
    return;
  }
  this->writing_ = true;
  switch (subject->type) {
#if LV_USE_FLOAT
    case LV_SUBJECT_TYPE_FLOAT:
      lv_subject_set_float(subject, value);
      break;
#endif
    default:
      ESP_LOGW(TAG, "Subject type %u cannot take a number", (unsigned) subject->type);
      break;
  }
  this->writing_ = false;
}

void Subject::set_text(const std::string &value) {
  auto *subject = this->get_();
  if (subject == nullptr)
    return;
  if (subject->type == LV_SUBJECT_TYPE_STRING) {
    this->set_string(value);
    return;
  }
  char *end;
  float number = strtof(value.c_str(), &end);
  if (end == value.c_str()) {
    ESP_LOGW(TAG, "'%s' is not a number", value.c_str());
    return;
  }
  this->set_number(number);
}

int32_t Subject::get_int() const {
  auto *subject = this->get_();
  if (subject == nullptr)
    return 0;
  if (subject->type == LV_SUBJECT_TYPE_INT)
    return lv_subject_get_int(subject);
  return static_cast<int32_t>(lroundf(this->get_number()));
}

float Subject::get_float() const { return this->get_number(); }

std::string Subject::get_string() const {
  auto *subject = this->get_();
  if (subject == nullptr)
    return {};
  switch (subject->type) {
    case LV_SUBJECT_TYPE_STRING:
      return lv_subject_get_string(subject);
    case LV_SUBJECT_TYPE_INT:
      return std::to_string(lv_subject_get_int(subject));
    default:
      return format_number(this->get_number(), 2);
  }
}

float Subject::get_number() const {
  auto *subject = this->get_();
  if (subject == nullptr)
    return NAN;
  switch (subject->type) {
    case LV_SUBJECT_TYPE_INT:
      return static_cast<float>(lv_subject_get_int(subject));
#if LV_USE_FLOAT
    case LV_SUBJECT_TYPE_FLOAT:
      return lv_subject_get_float(subject);
#endif
    case LV_SUBJECT_TYPE_STRING:
      return strtof(lv_subject_get_string(subject), nullptr);
    default:
      return NAN;
  }
}

#ifdef USE_SENSOR
void Subject::bind(sensor::Sensor *source) {
  source->add_on_state_callback([this](float x) { this->set_number(x); });
  this->add_initial_sync([this, source]() {
    if (source->has_state())
      this->set_number(source->state);
  });
}
#endif

#ifdef USE_TEXT_SENSOR
void Subject::bind(text_sensor::TextSensor *source) {
  source->add_on_state_callback([this](const std::string &x) { this->set_text(x); });
  this->add_initial_sync([this, source]() {
    if (source->has_state())
      this->set_text(source->state);
  });
}
#endif

#ifdef USE_BINARY_SENSOR
void Subject::bind(binary_sensor::BinarySensor *source) {
  source->add_on_state_callback([this](bool x) { this->set_int(x); });
  this->add_initial_sync([this, source]() {
    if (source->has_state())
      this->set_int(source->state);
  });
}
#endif

#ifdef USE_SWITCH
void Subject::bind(switch_::Switch *target) {
  target->add_on_state_callback([this](bool x) { this->set_int(x); });
  this->add_on_ui_change([this, target]() {
    bool on = this->get_int() != 0;
    if (on != target->state) {
      if (on) {
        target->turn_on();
      } else {
        target->turn_off();
      }
    }
  });
  this->add_initial_sync([this, target]() { this->set_int(target->state); });
}
#endif

#ifdef USE_NUMBER
void Subject::bind(number::Number *target) {
  target->add_on_state_callback([this](float x) { this->set_number(x); });
  this->add_on_ui_change([this, target]() {
    auto call = target->make_call();
    call.set_value(this->get_number());
    call.perform();
  });
  this->add_initial_sync([this, target]() {
    if (target->has_state())
      this->set_number(target->state);
  });
}
#endif

void LvglProUi::setup() {
  LVGL_PRO_UI_INIT("");
  for (auto *subject : this->subjects_)
    subject->setup();
  if (this->screen_ != nullptr) {
    lv_obj_t *screen = this->screen_();
    if (screen != nullptr) {
      lv_screen_load(screen);
    } else {
      ESP_LOGE(TAG, "The start screen was not created");
    }
  }
}

void LvglProUi::dump_config() {
  ESP_LOGCONFIG(TAG,
                "LVGL Pro UI:\n"
                "  Project: %s\n"
                "  Bound subjects: %u",
                LVGL_PRO_UI_PROJECT_NAME, (unsigned) this->subjects_.size());
}

}  // namespace esphome::lvgl_pro_ui
