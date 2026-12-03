#include "mjpeg_camera.h"

#include <cstring>
#include <strings.h>

#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"

namespace esphome::mjpeg_camera {

static const char *const TAG = "mjpeg_camera";

// Largest single JPEG frame accepted from the stream.
static constexpr size_t INPUT_BUFFER_SIZE = 512 * 1024;
static constexpr size_t READ_CHUNK = 16 * 1024;
static constexpr int HTTP_TIMEOUT_MS = 5000;
static constexpr uint32_t RETRY_DELAY_MS = 3000;

static size_t align16(size_t v) { return (v + 15) & ~size_t(15); }

void MjpegCamera::setup() {
  jpeg_decode_engine_cfg_t engine_cfg = {
      .intr_priority = 0,
      .timeout_ms = 200,
  };
  if (jpeg_new_decoder_engine(&engine_cfg, &this->decoder_) != ESP_OK) {
    ESP_LOGE(TAG, "Could not create the JPEG decoder");
    this->mark_failed();
    return;
  }

  jpeg_decode_memory_alloc_cfg_t in_cfg = {.buffer_direction = JPEG_DEC_ALLOC_INPUT_BUFFER};
  this->input_ = (uint8_t *) jpeg_alloc_decoder_mem(INPUT_BUFFER_SIZE, &in_cfg, &this->input_size_);

  jpeg_decode_memory_alloc_cfg_t out_cfg = {.buffer_direction = JPEG_DEC_ALLOC_OUTPUT_BUFFER};
  size_t wanted = align16(this->max_width_) * align16(this->max_height_) * 2;
  size_t allocated[2]{};
  for (int i = 0; i < 2; i++)
    this->buffers_[i] = (uint8_t *) jpeg_alloc_decoder_mem(wanted, &out_cfg, &allocated[i]);
  this->buffer_size_ = std::min(allocated[0], allocated[1]);

  if (this->input_ == nullptr || this->buffers_[0] == nullptr || this->buffers_[1] == nullptr) {
    ESP_LOGE(TAG, "Could not allocate frame buffers");
    this->mark_failed();
    return;
  }

  // TLS 1.3 (mbedTLS) plus esp_http_client need well over 8 KB of stack.
  // Runs on core 0 at low priority: decrypting the stream is CPU heavy and
  // must never starve ESPHome's loop task (core 1) or the network tasks.
  if (xTaskCreatePinnedToCore(task_entry_, "mjpeg_camera", 16384, this, 1, &this->task_handle_, 0) != pdPASS) {
    ESP_LOGE(TAG, "Could not create the streaming task");
    this->mark_failed();
  }
}

void MjpegCamera::dump_config() {
  ESP_LOGCONFIG(TAG,
                "MJPEG camera:\n"
                "  URL: %s\n"
                "  Login: %s\n"
                "  Max size: %dx%d",
                this->url_.c_str(), this->login_url_.empty() ? "none" : this->login_url_.c_str(), this->max_width_,
                this->max_height_);
}

void MjpegCamera::start(lv_obj_t *parent) {
  if (this->is_failed())
    return;
  if (this->image_ == nullptr) {
    this->image_ = lv_image_create(parent);
    lv_obj_center(this->image_);
    lv_obj_remove_flag(this->image_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(this->image_, LV_OBJ_FLAG_HIDDEN);
  }
  if (this->running_)
    return;
  this->running_ = true;
  xTaskNotifyGive(this->task_handle_);
}

void MjpegCamera::stop() {
  this->running_ = false;
  if (this->image_ != nullptr)
    lv_obj_add_flag(this->image_, LV_OBJ_FLAG_HIDDEN);
}

void MjpegCamera::loop() {
  if (!this->frame_ready_)
    return;
  int back = 1 - this->front_;
  if (this->running_ && this->image_ != nullptr) {
    lv_image_set_src(this->image_, &this->dsc_[back]);
    lv_obj_center(this->image_);
    lv_obj_remove_flag(this->image_, LV_OBJ_FLAG_HIDDEN);
    this->front_ = back;
  }
  this->frame_ready_ = false;
}

void MjpegCamera::task_entry_(void *arg) { static_cast<MjpegCamera *>(arg)->task_(); }

void MjpegCamera::task_() {
  while (true) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    while (this->running_) {
      if (!this->login_url_.empty() && this->token_.empty() && !this->login_()) {
        vTaskDelay(pdMS_TO_TICKS(RETRY_DELAY_MS));
        continue;
      }
      this->stream_();
      if (this->running_)
        vTaskDelay(pdMS_TO_TICKS(RETRY_DELAY_MS));
    }
  }
}

static std::string json_escape(const std::string &s) {
  std::string out;
  for (char c : s) {
    if (c == '"' || c == '\\')
      out += '\\';
    out += c;
  }
  return out;
}

static esp_err_t login_event_handler(esp_http_client_event_t *evt) {
  if (evt->event_id != HTTP_EVENT_ON_HEADER || strcasecmp(evt->header_key, "Set-Cookie") != 0)
    return ESP_OK;
  static const char PREFIX[] = "frigate_token=";
  const char *value = evt->header_value;
  if (strncmp(value, PREFIX, sizeof(PREFIX) - 1) != 0)
    return ESP_OK;
  value += sizeof(PREFIX) - 1;
  const char *end = strchr(value, ';');
  auto *token = static_cast<std::string *>(evt->user_data);
  token->assign(value, end ? end - value : strlen(value));
  return ESP_OK;
}

bool MjpegCamera::login_() {
  esp_http_client_config_t cfg = {};
  cfg.url = this->login_url_.c_str();
  cfg.method = HTTP_METHOD_POST;
  cfg.timeout_ms = HTTP_TIMEOUT_MS;
  cfg.event_handler = login_event_handler;
  cfg.user_data = &this->token_;
  cfg.skip_cert_common_name_check = true;
  esp_http_client_handle_t client = esp_http_client_init(&cfg);
  if (client == nullptr)
    return false;

  std::string body =
      "{\"user\":\"" + json_escape(this->username_) + "\",\"password\":\"" + json_escape(this->password_) + "\"}";
  esp_http_client_set_header(client, "Content-Type", "application/json");
  esp_http_client_set_post_field(client, body.c_str(), body.size());
  this->token_.clear();
  esp_err_t err = esp_http_client_perform(client);
  int status = esp_http_client_get_status_code(client);
  esp_http_client_cleanup(client);

  if (err != ESP_OK || status != 200 || this->token_.empty()) {
    ESP_LOGW(TAG, "Login failed (%s, HTTP %d)", esp_err_to_name(err), status);
    this->token_.clear();
    return false;
  }
  ESP_LOGD(TAG, "Logged in");
  return true;
}

void MjpegCamera::stream_() {
  esp_http_client_config_t cfg = {};
  cfg.url = this->url_.c_str();
  cfg.timeout_ms = HTTP_TIMEOUT_MS;
  cfg.buffer_size = 4096;
  cfg.skip_cert_common_name_check = true;
  esp_http_client_handle_t client = esp_http_client_init(&cfg);
  if (client == nullptr)
    return;
  std::string auth;
  if (!this->token_.empty()) {
    auth = "Bearer " + this->token_;
    esp_http_client_set_header(client, "Authorization", auth.c_str());
  }

  esp_err_t err = esp_http_client_open(client, 0);
  if (err != ESP_OK) {
    ESP_LOGW(TAG, "Could not connect: %s", esp_err_to_name(err));
    esp_http_client_cleanup(client);
    return;
  }
  esp_http_client_fetch_headers(client);
  int status = esp_http_client_get_status_code(client);
  if (status == 401 || status == 403) {
    ESP_LOGW(TAG, "Not authorised (HTTP %d), logging in again", status);
    this->token_.clear();
  } else if (status != 200) {
    ESP_LOGW(TAG, "Unexpected HTTP status %d", status);
  } else {
    ESP_LOGD(TAG, "Streaming");
    // Frames are found by their JPEG start (FFD8) and end (FFD9) markers, so
    // the multipart boundaries and part headers are simply skipped.
    uint8_t *buf = this->input_;
    size_t len = 0;
    size_t scan = 0;
    bool in_frame = false;
    while (this->running_) {
      if (len == this->input_size_) {
        ESP_LOGW(TAG, "Frame larger than %u bytes, skipping", (unsigned) this->input_size_);
        len = 0;
        scan = 0;
        in_frame = false;
      }
      int n = esp_http_client_read(client, (char *) buf + len, std::min(READ_CHUNK, this->input_size_ - len));
      if (n <= 0) {
        ESP_LOGW(TAG, "Stream ended (%d)", n);
        break;
      }
      len += n;
      // Let the idle task (and its watchdog) run between reads.
      vTaskDelay(1);

      while (true) {
        if (!in_frame) {
          size_t i = scan;
          while (i + 1 < len && !(buf[i] == 0xFF && buf[i + 1] == 0xD8))
            i++;
          if (i + 1 >= len) {
            // Keep a trailing 0xFF in case it starts the next marker.
            bool keep = len > 0 && buf[len - 1] == 0xFF;
            if (keep)
              buf[0] = 0xFF;
            len = keep ? 1 : 0;
            scan = 0;
            break;
          }
          if (i > 0)
            memmove(buf, buf + i, len - i);
          len -= i;
          in_frame = true;
          scan = 2;
        }
        size_t i = scan;
        while (i + 1 < len && !(buf[i] == 0xFF && buf[i + 1] == 0xD9))
          i++;
        if (i + 1 >= len) {
          scan = len > 2 ? len - 1 : 2;
          break;
        }
        size_t frame_len = i + 2;
        this->decode_frame_(buf, frame_len);
        memmove(buf, buf + frame_len, len - frame_len);
        len -= frame_len;
        in_frame = false;
        scan = 0;
      }
    }
  }
  esp_http_client_close(client);
  esp_http_client_cleanup(client);
}

void MjpegCamera::decode_frame_(const uint8_t *data, size_t len) {
  // Drop frames while the main loop hasn't picked up the previous one yet.
  if (this->frame_ready_) {
    this->dropped_++;
    return;
  }

  jpeg_decode_picture_info_t info;
  if (jpeg_decoder_get_info(data, len, &info) != ESP_OK) {
    ESP_LOGV(TAG, "Not a valid JPEG frame");
    return;
  }
  // The decoder writes whole 16x16 blocks, so lines are padded to 16 pixels.
  uint32_t width = align16(info.width);
  uint32_t height = align16(info.height);
  if (width * height * 2 > this->buffer_size_ || info.width > (uint32_t) this->max_width_ ||
      info.height > (uint32_t) this->max_height_) {
    ESP_LOGW(TAG, "Frame %ux%u is larger than %dx%d, skipping", (unsigned) info.width, (unsigned) info.height,
             this->max_width_, this->max_height_);
    return;
  }

  int back = 1 - this->front_;
  jpeg_decode_cfg_t decode_cfg = {
      .output_format = JPEG_DECODE_OUT_FORMAT_RGB565,
      .rgb_order = JPEG_DEC_RGB_ELEMENT_ORDER_BGR,
      .conv_std = JPEG_YUV_RGB_CONV_STD_BT601,
  };
  uint32_t out_size = 0;
  esp_err_t err = jpeg_decoder_process(this->decoder_, &decode_cfg, data, len, this->buffers_[back],
                                       this->buffer_size_, &out_size);
  if (err != ESP_OK) {
    ESP_LOGW(TAG, "Decoding failed: %s", esp_err_to_name(err));
    return;
  }

  lv_image_dsc_t &dsc = this->dsc_[back];
  memset(&dsc, 0, sizeof(dsc));
  dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
  dsc.header.cf = LV_COLOR_FORMAT_RGB565;
  dsc.header.w = width;
  dsc.header.h = info.height;
  dsc.header.stride = width * 2;
  dsc.data = this->buffers_[back];
  dsc.data_size = width * info.height * 2;
  this->frame_ready_ = true;

  this->frames_++;
  uint32_t now = millis();
  if (now - this->stats_start_ >= 10000) {
    ESP_LOGD(TAG, "%ux%u, %.1f fps, %u frames dropped, stack left %u bytes, internal RAM free %u (min %u)",
             (unsigned) info.width, (unsigned) info.height, this->frames_ * 1000.0f / (now - this->stats_start_),
             (unsigned) this->dropped_, (unsigned) uxTaskGetStackHighWaterMark(nullptr),
             (unsigned) heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned) heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
    this->stats_start_ = now;
    this->frames_ = 0;
    this->dropped_ = 0;
  }
}

}  // namespace esphome::mjpeg_camera
