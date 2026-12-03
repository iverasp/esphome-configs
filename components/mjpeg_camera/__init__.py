"""MJPEG camera viewer for the ESP32-P4.

Streams an MJPEG feed (e.g. Frigate's /api/<camera>) over HTTP(S), decodes the
frames with the P4's hardware JPEG decoder and shows them in an LVGL image
created inside a container passed to ``start()``.
"""

import esphome.codegen as cg
from esphome.components import esp32
from esphome.components.esp32.const import VARIANT_ESP32P4
import esphome.config_validation as cv
from esphome.const import CONF_ID, CONF_PASSWORD, CONF_URL, CONF_USERNAME

CODEOWNERS = ["@iver"]
DEPENDENCIES = ["esp32", "lvgl"]
MULTI_CONF = True

CONF_LOGIN_URL = "login_url"
CONF_MAX_WIDTH = "max_width"
CONF_MAX_HEIGHT = "max_height"

mjpeg_camera_ns = cg.esphome_ns.namespace("mjpeg_camera")
MjpegCamera = mjpeg_camera_ns.class_("MjpegCamera", cg.Component)

CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(MjpegCamera),
            cv.Required(CONF_URL): cv.url,
            # Frigate login endpoint (POST {"user", "password"} -> JWT cookie).
            # Without it the stream is requested unauthenticated.
            cv.Optional(CONF_LOGIN_URL): cv.url,
            cv.Optional(CONF_USERNAME): cv.string,
            cv.Optional(CONF_PASSWORD): cv.string,
            # Frame buffers are sized for this; larger frames are skipped.
            cv.Optional(CONF_MAX_WIDTH, default=1280): cv.int_range(min=16, max=4096),
            cv.Optional(CONF_MAX_HEIGHT, default=800): cv.int_range(min=16, max=4096),
        }
    ).extend(cv.COMPONENT_SCHEMA),
    esp32.only_on_variant(supported=[VARIANT_ESP32P4]),
)


def _final_validate(config):
    # Frigate's nginx only accepts TLS 1.3, which needs mbedTLS to keep the
    # peer certificate. This has to be flagged before esp32's to_code runs.
    esp32.require_mbedtls_peer_cert()
    esp32.require_mbedtls_sha512()
    return config


FINAL_VALIDATE_SCHEMA = _final_validate


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)

    cg.add(var.set_url(config[CONF_URL]))
    if CONF_LOGIN_URL in config:
        cg.add(var.set_login_url(config[CONF_LOGIN_URL]))
    if CONF_USERNAME in config:
        cg.add(var.set_username(config[CONF_USERNAME]))
    if CONF_PASSWORD in config:
        cg.add(var.set_password(config[CONF_PASSWORD]))
    cg.add(var.set_max_size(config[CONF_MAX_WIDTH], config[CONF_MAX_HEIGHT]))

    esp32.include_builtin_idf_component("esp_http_client")
    esp32.include_builtin_idf_component("esp-tls")
    esp32.include_builtin_idf_component("tcp_transport")
    esp32.include_builtin_idf_component("esp_driver_jpeg")
    # Frigate's TLS certificate is self-signed: don't verify it.
    esp32.add_idf_sdkconfig_option("CONFIG_ESP_TLS_INSECURE", True)
    esp32.add_idf_sdkconfig_option("CONFIG_ESP_TLS_SKIP_SERVER_CERT_VERIFY", True)
    # Frigate's nginx only accepts TLS 1.3 (see _final_validate).
    esp32.add_idf_sdkconfig_option("CONFIG_MBEDTLS_SSL_PROTO_TLS1_3", True)
    # Keep mbedTLS' buffers (16 KB+ per connection) in PSRAM. Internal RAM is
    # needed by esp-hosted, which copies every received Wi-Fi packet into it
    # and aborts when that allocation fails.
    esp32.add_idf_sdkconfig_option("CONFIG_MBEDTLS_INTERNAL_MEM_ALLOC", False)
    esp32.add_idf_sdkconfig_option("CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC", True)
    # The hardware AES engine uses DMA and needs internal DMA memory for every
    # block it decrypts (the TLS buffers above are in PSRAM). Under streaming
    # load that memory is fragmented and the allocations fail, dropping the
    # connection. Software AES has no such needs and is fast enough here.
    esp32.add_idf_sdkconfig_option("CONFIG_MBEDTLS_HARDWARE_AES", False)
