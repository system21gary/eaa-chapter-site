idf_component_register(
    SRCS
        "main.c"
        "ui.c"
        "ui_widgets.c"
        "ui_clock.c"
        "font_clock_56.c"
        "font_height_16.c"
        "ui_settings.c"
        "ui_home.c"
        "ui_planes.c"
        "ui_radar.c"
        "ui_gary.c"
        "ui_system.c"
        "traffic.c"
        "geo.c"
        "airports.c"
        "airports_data.c"
        "adsb.c"
        "adsb_parse.c"
        "ogn_parse.c"
        "gary.c"
        "internal_stack.c"
        "gary_track.c"
        "forecast.c"
        "forecast_parse.c"
        "map_data.c"
        "map.c"
        "web_util.c"
        "portal.c"
        "webconfig.c"
        "health.c"
        "healthweb.c"
        "runway_use.c"
        "vitals.c"
        "../components/waveshare_rgb_lcd_port.c"
    INCLUDE_DIRS
        "."
        "../components"
    EMBED_TXTFILES
        "health.html")

idf_build_get_property(build_components BUILD_COMPONENTS)
if("lvgl" IN_LIST build_components)
    idf_component_get_property(lvgl_lib lvgl COMPONENT_LIB)
elseif("lvgl__lvgl" IN_LIST build_components)
    idf_component_get_property(lvgl_lib lvgl__lvgl COMPONENT_LIB)
endif()

if(lvgl_lib)
    target_compile_options(${lvgl_lib} PRIVATE -Wno-format)
endif()
