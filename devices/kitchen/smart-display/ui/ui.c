/**
 * @file ui.c
 */

/*********************
 *      INCLUDES
 *********************/

#include "ui.h"

/*********************
 *      DEFINES
 *********************/

/**********************
 *      TYPEDEFS
 **********************/

/**********************
 *  STATIC PROTOTYPES
 **********************/

/**********************
 *  STATIC VARIABLES
 **********************/

/**********************
 *      MACROS
 **********************/

/**********************
 *   GLOBAL FUNCTIONS
 **********************/

void ui_init(const char * asset_path)
{
    LV_LOG("Initializing custom C code using LVGL v%d.%d.%d", LVGL_VERSION_MAJOR, LVGL_VERSION_MINOR, LVGL_VERSION_PATCH);

    ui_init_gen(asset_path);

    /* The voice overlay lives on the top layer, so it shows above every screen */
    voice_overlay_create(lv_layer_top());
}

/* Event callbacks referenced from the XML. These are weak fallbacks for the
 * simulator: on the device, `events:` in the lvgl_pro_ui YAML config defines
 * the real ones. */

__attribute__((weak)) void media_previous_cb(lv_event_t * e)
{
    LV_UNUSED(e);
    LV_LOG_USER("media: previous");
}

__attribute__((weak)) void media_next_cb(lv_event_t * e)
{
    LV_UNUSED(e);
    LV_LOG_USER("media: next");
}

__attribute__((weak)) void app_baby_cam_open_cb(lv_event_t * e)
{
    LV_UNUSED(e);
    LV_LOG_USER("open app: baby cam");
}

__attribute__((weak)) void app_recipes_open_cb(lv_event_t * e)
{
    LV_UNUSED(e);
    LV_LOG_USER("open app: recipes");
}

__attribute__((weak)) void voice_dismiss_cb(lv_event_t * e)
{
    LV_UNUSED(e);
    LV_LOG_USER("voice: dismissed");
}

/**********************
 *   STATIC FUNCTIONS
 **********************/