"""Runs a UI exported from LVGL Pro (LVGL Editor) on ESPHome's LVGL instance.

ESPHome's ``lvgl`` component drives the display, touch and the LVGL loop. This
component compiles the exported C project into the firmware, loads its start
screen, and connects the project's global subjects to ESPHome entities:

    lvgl_pro_ui:
      path: ui                      # the LVGL Pro project folder
      subjects:
        - subject: subject_temp
          sensor: outdoor_temp      # ESPHome -> UI
        - subject: subject_light
          switch: kitchen_light     # two-way
        - subject: subject_playing
          on_value:                 # UI -> ESPHome, only for changes made in the UI
            - media_player.toggle: player
      events:
        - callback: media_next_cb   # an <event_cb callback="..."/> from the XML
          then:
            - media_player.next: player

Any subject can be written from an automation with ``lvgl_pro_ui.subject.set``.
"""

from dataclasses import dataclass, field
from pathlib import Path
import re

from esphome import automation
import esphome.codegen as cg
from esphome.components import binary_sensor, number, sensor, switch, text_sensor
from esphome.components.lvgl import defines as lv_df
from esphome.components.lvgl.lvcode import LvglComponent
import esphome.config_validation as cv
from esphome.const import (
    CONF_ID,
    CONF_PATH,
    CONF_SENSOR,
    CONF_SWITCH,
    CONF_TRIGGER_ID,
    CONF_VALUE,
)
from esphome.core import CORE, ID
from esphome.helpers import copy_file_if_changed, write_file_if_changed

CODEOWNERS = ["@iverasp"]
DEPENDENCIES = ["lvgl"]

CONF_BINARY_SENSOR = "binary_sensor"
CONF_CALLBACK = "callback"
CONF_EVENTS = "events"
CONF_LVGL_ID = "lvgl_id"
CONF_NUMBER = "number"
CONF_ON_VALUE = "on_value"
CONF_SCREEN = "screen"
CONF_SUBJECT = "subject"
CONF_SUBJECTS = "subjects"
CONF_TEXT_SENSOR = "text_sensor"

DOMAIN = "lvgl_pro_ui"
SRC_DIR = "lvgl_pro_ui_project"
WRAPPER_HEADER = "lvgl_pro_ui_project.h"

lvgl_pro_ui_ns = cg.esphome_ns.namespace("lvgl_pro_ui")
LvglProUi = lvgl_pro_ui_ns.class_("LvglProUi", cg.Component)
Subject = lvgl_pro_ui_ns.class_("Subject")
SubjectChangeTrigger = lvgl_pro_ui_ns.class_("SubjectChangeTrigger", automation.Trigger)
SetSubjectAction = lvgl_pro_ui_ns.class_("SetSubjectAction", automation.Action)

SUBJECT_CTYPES = {
    "INT": cg.int32,
    "FLOAT": cg.float_,
    "STRING": cg.std_string,
}

# lv_<name>_create() -> LV_USE_<NAME>
LVGL_WIDGETS = {
    "animimg", "arc", "arclabel", "bar", "button", "buttonmatrix", "calendar", "canvas",
    "chart", "checkbox", "dropdown", "image", "imagebutton", "keyboard", "label", "led",
    "line", "list", "lottie", "menu", "msgbox", "roller", "scale", "slider", "spinbox",
    "spinner", "switch", "table", "tabview", "textarea", "tileview", "win",
}  # fmt: skip
WIDGET_ALIASES = {"spangroup": "span"}

BINDING_KEYS = (CONF_SENSOR, CONF_TEXT_SENSOR, CONF_BINARY_SENSOR, CONF_SWITCH, CONF_NUMBER)


@dataclass
class Project:
    root: Path
    name: str
    subjects: dict[str, str] = field(default_factory=dict)  # name -> INT/FLOAT/STRING/...
    events: set[str] = field(default_factory=set)
    permanent_screens: list[str] = field(default_factory=list)
    screens: list[str] = field(default_factory=list)  # created on demand with <name>_create()
    sources: list[Path] = field(default_factory=list)


def _cmake_sources(root: Path, file: Path) -> list[Path]:
    if not file.is_file():
        return []
    text = re.sub(r"#.*", "", file.read_text())
    return [root / rel for rel in re.findall(r"\$\{CMAKE_CURRENT_LIST_DIR\}/(\S+\.c)\b", text)]


def _parse_project(root: Path) -> Project:
    names = [
        p.name.removesuffix("_gen.h")
        for p in root.glob("*_gen.h")
        if (root / p.name.replace("_gen.h", ".h")).is_file()
    ]
    if len(names) != 1:
        raise cv.Invalid(
            f"No exported C code found in {root}. Open the project in LVGL Editor and "
            "export it (Ctrl+E), or run 'lvglpro generate'."
        )
    project = Project(root, names[0])
    gen_h = (root / f"{project.name}_gen.h").read_text()
    gen_c = (root / f"{project.name}_gen.c").read_text()

    for name, kind in re.findall(
        r"^\s*(\w+)\s*=\s*lv_subject_create\(LV_SUBJECT_TYPE_(\w+)\)", gen_c, re.M
    ):
        project.subjects[name] = kind
    project.events = set(re.findall(r"^void (\w+)\(lv_event_t \* e\);", gen_h, re.M))
    project.permanent_screens = re.findall(r"^extern lv_obj_t \* (\w+);", gen_h, re.M)
    for header in sorted((root / "screens").glob("*_gen.h")):
        for screen in re.findall(r"^lv_obj_t \* (\w+)_create\(void\);", header.read_text(), re.M):
            if screen not in project.permanent_screens:
                project.screens.append(screen)

    project.sources = _cmake_sources(root, root / "file_list_gen.cmake") + _cmake_sources(
        root, root / "user_config.cmake"
    )
    missing = [str(p.relative_to(root)) for p in project.sources if not p.is_file()]
    if missing:
        raise cv.Invalid(
            f"The export in {root} is incomplete, missing: {', '.join(missing)}. Export it again."
        )
    return project


def _enable_lvgl_features(project: Project) -> None:
    """ESPHome writes lv_conf.h from what its own YAML uses, and turns every other
    widget off. Turn on what the exported code needs."""
    code = "\n".join(p.read_text(errors="ignore") for p in project.sources)
    lv_df.add_lv_use("observer")
    for widget in set(re.findall(r"\blv_(\w+)_create\(", code)):
        widget = WIDGET_ALIASES.get(widget, widget)
        if widget in LVGL_WIDGETS:
            lv_df.add_lv_use(widget)
    if re.search(r"\blv_obj_set_flex_\w+\(|LV_LAYOUT_FLEX", code):
        lv_df.add_lv_use("flex")
    if re.search(r"\blv_obj_set_grid_\w+\(|LV_LAYOUT_GRID", code):
        lv_df.add_lv_use("grid")
    # Scaled images (inner_align, scale, rotation) go through lv_draw_sw_transform,
    # which only handles RGB565 when RGB565A8 is enabled as well.
    if re.search(r"\blv_image_set_(inner_align|scale\w*|rotation)\(", code):
        lv_df.add_define("LV_DRAW_SW_SUPPORT_RGB565A8", "1")
    if "lv_obj_set_name(" in code:
        lv_df.add_define("LV_USE_OBJ_NAME", "1")
    if "lv_translation_" in code:
        lv_df.add_define("LV_USE_TRANSLATION", "1")
    if "lv_theme_simple_init" in code:
        lv_df.add_define("LV_USE_THEME_SIMPLE", "1")
    if "FLOAT" in project.subjects.values() or "lv_subject_set_float" in code:
        lv_df.add_define("LV_USE_FLOAT", "1")


def get_project() -> Project:
    return CORE.data[DOMAIN]["project"]


def _load_project(config):
    root = CORE.relative_config_path(config[CONF_PATH])
    if not root.is_dir():
        raise cv.Invalid(f"LVGL Pro project folder not found: {root}", [CONF_PATH])
    project = _parse_project(root)
    data = CORE.data.setdefault(DOMAIN, {})
    data["project"] = project
    data["main_id"] = config[CONF_ID]
    _enable_lvgl_features(project)

    all_screens = project.permanent_screens + project.screens
    if CONF_SCREEN not in config:
        if not all_screens:
            raise cv.Invalid("The project has no screens")
        config[CONF_SCREEN] = all_screens[0]
    elif config[CONF_SCREEN] not in all_screens:
        raise cv.Invalid(
            f"Unknown screen '{config[CONF_SCREEN]}', the project has: {', '.join(all_screens)}",
            [CONF_SCREEN],
        )

    for i, conf in enumerate(config[CONF_SUBJECTS]):
        _check_subject(conf[CONF_SUBJECT], [CONF_SUBJECTS, i, CONF_SUBJECT])
    for i, conf in enumerate(config[CONF_EVENTS]):
        if conf[CONF_CALLBACK] not in project.events:
            raise cv.Invalid(
                f"Unknown event callback '{conf[CONF_CALLBACK]}', the project has: "
                f"{', '.join(sorted(project.events)) or 'none'}",
                [CONF_EVENTS, i, CONF_CALLBACK],
            )
    return config


def _check_subject(name: str, path=None) -> str:
    subjects = get_project().subjects
    if name not in subjects:
        raise cv.Invalid(
            f"Unknown subject '{name}', the project has: {', '.join(subjects)}", path
        )
    if subjects[name] not in SUBJECT_CTYPES:
        raise cv.Invalid(f"Subject '{name}' has unsupported type {subjects[name]}", path)
    return name


SUBJECT_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.Required(CONF_SUBJECT): cv.valid_name,
            cv.Optional(CONF_SENSOR): cv.use_id(sensor.Sensor),
            cv.Optional(CONF_TEXT_SENSOR): cv.use_id(text_sensor.TextSensor),
            cv.Optional(CONF_BINARY_SENSOR): cv.use_id(binary_sensor.BinarySensor),
            cv.Optional(CONF_SWITCH): cv.use_id(switch.Switch),
            cv.Optional(CONF_NUMBER): cv.use_id(number.Number),
            cv.Optional(CONF_ON_VALUE): automation.validate_automation(
                {cv.GenerateID(CONF_TRIGGER_ID): cv.declare_id(SubjectChangeTrigger)}
            ),
        }
    ),
    cv.has_at_most_one_key(*BINDING_KEYS),
    cv.has_at_least_one_key(*BINDING_KEYS, CONF_ON_VALUE),
)

CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(LvglProUi),
            cv.GenerateID(CONF_LVGL_ID): cv.use_id(LvglComponent),
            cv.Required(CONF_PATH): cv.string,
            cv.Optional(CONF_SCREEN): cv.valid_name,
            cv.Optional(CONF_SUBJECTS, default=[]): cv.ensure_list(SUBJECT_SCHEMA),
            cv.Optional(CONF_EVENTS, default=[]): automation.validate_automation(
                {
                    cv.GenerateID(CONF_TRIGGER_ID): cv.declare_id(automation.Trigger.template()),
                    cv.Required(CONF_CALLBACK): cv.valid_name,
                }
            ),
        }
    ).extend(cv.COMPONENT_SCHEMA),
    _load_project,
)


def _copy_sources(project: Project) -> Path:
    """The ESP-IDF build compiles every .c file under src/, so copy exactly the
    exported sources there, plus all headers, and drop files that went away."""
    dest = CORE.relative_src_path(SRC_DIR)
    skip = {"sim", "build", "preview-build", "preview-bin", ".vscode"}
    headers = [
        p
        for p in project.root.rglob("*.h")
        if not skip.intersection(p.relative_to(project.root).parts)
    ]
    wanted = set()
    for src in project.sources + headers:
        rel = src.relative_to(project.root)
        copy_file_if_changed(src, dest / rel)
        wanted.add(dest / rel)
    wrapper = dest / WRAPPER_HEADER
    write_file_if_changed(
        wrapper,
        f"#pragma once\n"
        f'#include "{project.name}.h"\n'
        f'#define LVGL_PRO_UI_PROJECT_NAME "{project.name}"\n'
        f"#define LVGL_PRO_UI_INIT(asset_path) {project.name}_init(asset_path)\n",
    )
    wanted.add(wrapper)
    for stale in [p for p in dest.rglob("*") if p.is_file() and p not in wanted]:
        stale.unlink()
    return dest


async def get_subject(name: str):
    """The proxy of a subject, created the first time it is referenced."""
    main = await cg.get_variable(CORE.data[DOMAIN]["main_id"])
    subjects = CORE.data[DOMAIN].setdefault("proxies", {})
    if name not in subjects:
        proxy_id = ID(f"lvgl_pro_ui_{name}", is_declaration=True, type=Subject)
        proxy = cg.new_Pvariable(proxy_id, cg.RawExpression(f"&{name}"))
        cg.add(main.add_subject(proxy))
        subjects[name] = proxy
    return subjects[name]


async def to_code(config):
    project = get_project()
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    await cg.get_variable(config[CONF_LVGL_ID])

    _copy_sources(project)
    cg.add_build_flag("-DLV_LVGL_H_INCLUDE_SIMPLE")

    screen = config[CONF_SCREEN]
    expr = screen if screen in project.permanent_screens else f"{screen}_create()"
    cg.add(var.set_screen(cg.RawExpression(f"[]() -> lv_obj_t * {{ return {expr}; }}")))

    for conf in config[CONF_SUBJECTS]:
        name = conf[CONF_SUBJECT]
        proxy = await get_subject(name)
        for key in BINDING_KEYS:
            if key in conf:
                cg.add(proxy.bind(await cg.get_variable(conf[key])))
        ctype = SUBJECT_CTYPES[project.subjects[name]]
        for trigger_conf in conf.get(CONF_ON_VALUE, []):
            trigger_id = trigger_conf[CONF_TRIGGER_ID]
            trigger_id.type = SubjectChangeTrigger.template(ctype)
            trigger = cg.new_Pvariable(trigger_id, proxy)
            await automation.build_automation(trigger, [(ctype, "x")], trigger_conf)

    for conf in config[CONF_EVENTS]:
        trigger = cg.new_Pvariable(conf[CONF_TRIGGER_ID])
        await automation.build_automation(trigger, [], conf)
        # Defines the callback declared by the exported UI, overriding the weak
        # fallback in the project's own C file.
        cg.add_global(
            cg.RawStatement(
                f'extern "C" void {conf[CONF_CALLBACK]}(lv_event_t *e) '
                f"{{ {trigger}->trigger(); }}"
            )
        )


@automation.register_action(
    "lvgl_pro_ui.subject.set",
    SetSubjectAction,
    cv.Schema(
        {
            cv.Required(CONF_SUBJECT): cv.valid_name,
            cv.Required(CONF_VALUE): cv.templatable(cv.Any(cv.int_, cv.float_, cv.string)),
        }
    ),
    synchronous=True,
)
async def subject_set_to_code(config, action_id, template_arg, args):
    name = config[CONF_SUBJECT]
    project = get_project()
    if name not in project.subjects or project.subjects[name] not in SUBJECT_CTYPES:
        raise cv.Invalid(f"Unknown or unsupported subject '{name}' in lvgl_pro_ui.subject.set")
    proxy = await get_subject(name)
    ctype = SUBJECT_CTYPES[project.subjects[name]]
    var = cg.new_Pvariable(action_id, cg.TemplateArguments(ctype, *template_arg.args), proxy)
    value = config[CONF_VALUE]
    if not cg.is_template(value):
        value = {cg.int32: int, cg.float_: float, cg.std_string: str}[ctype](value)
    cg.add(var.set_value(await cg.templatable(value, args, ctype)))
    return var
