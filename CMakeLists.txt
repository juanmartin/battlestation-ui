# Battlestation bring-up firmware
cmake_minimum_required(VERSION 3.16)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(battlestation_ui)

# LVGL asserts (LV_ASSERT_MALLOC, LV_ASSERT_NULL, ...) default to `while(1);`,
# which freezes the panel without a trace. abort() panics instead: core dump to
# flash, then reboot. LVGL expands LV_ASSERT_HANDLER as a complete statement
# with no `;` after it, but a `;` cannot be passed through a compile
# definition here (the Unix Makefiles generator drops even $<SEMICOLON>), so
# the handler is a statement that needs none. lv_conf_internal.h only sets its
# default `#ifndef LV_ASSERT_HANDLER`; CONFIG_LV_ASSERT_HANDLER_INCLUDE pulls in
# stdlib.h for abort().
idf_component_get_property(lvgl_lib lvgl__lvgl COMPONENT_LIB)
target_compile_definitions(${lvgl_lib} PUBLIC "LV_ASSERT_HANDLER=if((abort(),0)){}")
