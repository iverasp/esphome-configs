#pragma once

#include <atomic>
#include <string>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <lvgl.h>
#include "driver/jpeg_decode.h"

#include "esphome/core/component.h"

namespace esphome::mjpeg_camera {

/// Streams an MJPEG feed in a background task, decodes each frame with the
/// hardware JPEG decoder into one of two RGB565 buffers and shows it in an
/// LVGL image. Only runs between start() and stop().
class MjpegCamera : public Component {
 public:
  void set_url(const std::string &url) { this->url_ = url; }
  void set_login_url(const std::string &url) { this->login_url_ = url; }
  void set_username(const std::string &username) { this->username_ = username; }
  void set_password(const std::string &password) { this->password_ = password; }
  void set_max_size(int width, int height) {
    this->max_width_ = width;
    this->max_height_ = height;
  }

  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::AFTER_CONNECTION; }

  /// Start streaming into an image centred in `parent` (created on first use).
  void start(lv_obj_t *parent);
  /// Stop streaming and hide the image.
  void stop();
  bool is_running() const { return this->running_; }

 protected:
  static void task_entry_(void *arg);
  void task_();
  bool login_();
  void stream_();
  void decode_frame_(const uint8_t *data, size_t len);

  std::string url_;
  std::string login_url_;
  std::string username_;
  std::string password_;
  int max_width_{1280};
  int max_height_{800};

  // Only touched by the streaming task.
  std::string token_;
  jpeg_decoder_handle_t decoder_{nullptr};
  uint8_t *input_{nullptr};
  size_t input_size_{0};
  uint32_t stats_start_{0};
  uint32_t frames_{0};
  uint32_t dropped_{0};

  // Frame buffers: the main loop shows buffers_[front_], the task decodes into
  // the other one. frame_ready_ hands a decoded frame over to the main loop;
  // the task doesn't touch the back buffer again until it has been swapped.
  uint8_t *buffers_[2]{nullptr, nullptr};
  size_t buffer_size_{0};
  lv_image_dsc_t dsc_[2]{};
  int front_{0};
  std::atomic<bool> frame_ready_{false};
  std::atomic<bool> running_{false};

  TaskHandle_t task_handle_{nullptr};
  lv_obj_t *image_{nullptr};
};

}  // namespace esphome::mjpeg_camera
