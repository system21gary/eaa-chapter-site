# For more information about build system see
# https://docs.espressif.com/projects/esp-idf/en/latest/api-guides/build-system.html
# The following five lines of boilerplate have to be in your project's
# CMakeLists in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.5)

# Settings recipe: sdkconfig.defaults (shared, in Git) plus, if present,
# sdkconfig.secrets (your Wi-Fi name and password; ignored by Git). Both are
# re-applied whenever sdkconfig is deleted, so deleting it no longer loses Wi-Fi.
set(SDKCONFIG_DEFAULTS "sdkconfig.defaults")
if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.secrets")
    list(APPEND SDKCONFIG_DEFAULTS "sdkconfig.secrets")
endif()

# The version, shown on the settings page and /health. Raise it for every
# update you install over Wi-Fi, so you can tell them apart.
set(PROJECT_VER "gift-1.0")  # see RELEASE-NOTES.md

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
add_compile_options("-Wno-attributes")
# The name: the update page only accepts a gift_radar build (not a Plane Radar one).
project(gift_radar)
