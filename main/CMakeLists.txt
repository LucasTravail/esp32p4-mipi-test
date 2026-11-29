# --- LVGL Pro Editor project -----------------------------------------------------------
# Create/open the editor project in ../ui (project name: esp32p4_ui) and export the C code into
# that same folder: every .c file below ../ui is compiled into this component, and every folder
# that contains a header is added to the include path (run `idf.py reconfigure` after the first export). Without an export the built-in demo UI is used.
set(UI_DIR ${CMAKE_CURRENT_LIST_DIR}/../ui)
file(GLOB_RECURSE UI_SRCS ${UI_DIR}/*.c)
file(GLOB_RECURSE UI_HDRS ${UI_DIR}/*.h)
# the editor project also contains a PC simulator and build folders: not part of the firmware
list(FILTER UI_SRCS EXCLUDE REGEX "/(sim|build|preview-build)/")
list(FILTER UI_HDRS EXCLUDE REGEX "/(sim|build|preview-build)/")
set(UI_INCLUDE_DIRS "")
foreach(h ${UI_HDRS})
    get_filename_component(d ${h} DIRECTORY)
    list(APPEND UI_INCLUDE_DIRS ${d})
endforeach()
list(REMOVE_DUPLICATES UI_INCLUDE_DIRS)

idf_component_register(SRCS "ui_zero.c" "app_qc.c" "main.c" "c2.c" "encoder.c" "watch_ui.c" "app_qc.c" "app_entraxe.c" "ui_icons.c" "ui_motion.c" "app_guided.c" "app_vis.c" "app_bord.c" "app_usi.c" "app_calc.c" "sleep.c" "ui_home.c" "ui_pick.c" "wave_fx.c" "ota.c" "setup.c" "ui_font.c" "ui_zero.c" ${UI_SRCS}
                       INCLUDE_DIRS "." ${UI_INCLUDE_DIRS}
                       EMBED_FILES "clip.bin" "value_font.ttf" "c2_blink.bin" REQUIRES nvs_flash app_update esp_rom esp_lcd esp_mm esp_driver_gpio esp_driver_i2c soc esp_system esp_timer esp_driver_uart esp_driver_ledc esp_driver_pcnt esp_hw_support esp_adc espressif__esp-serial-flasher lvgl__lvgl)

# the generated code includes "lvgl.h"
if(COMPONENT_LIB)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE LV_LVGL_H_INCLUDE_SIMPLE)
    idf_build_get_property(fw_ver PROJECT_VER)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE "FW_VERSION_STR=\"${fw_ver}\"")
endif()

# the shockwave effect (wave_fx.c) computes ~55 000 pixels per frame: build it for speed whatever the project optimisation level is
set_source_files_properties(${CMAKE_CURRENT_LIST_DIR}/wave_fx.c PROPERTIES COMPILE_OPTIONS "-O3")
