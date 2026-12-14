idf_component_register(
    SRCS
        "main.c"
        "ui.c"
        "ui_widgets.c"
        "ui_settings.c"
        "ui_radar.c"
        "ui_flights.c"
        "ui_movements.c"
        "ui_wx.c"
        "ui_picker.c"
        "ui_status.c"
        "ui_system.c"
        "ui_mirror.c"
        "traffic.c"
        "geo.c"
        "airports.c"
        "airports_data.c"
        "adsb.c"
        "adsb_parse.c"
        "routes.c"
        "route_info.c"
        "movements.c"
        "ogn_parse.c"
        "ogn.c"
        "ddb.c"
        "web_util.c"
        "portal.c"
        "webconfig.c"
        "health.c"
        "mirror_json.c"
        "mirror.c"
        "wx.c"
        "weather.c"
        "runway_use.c"
        "metar.c"
        "awos.c"
        "vitals.c"
        "../components/waveshare_rgb_lcd_port.c"
    INCLUDE_DIRS
        "."
        "../components"
    EMBED_TXTFILES
        "mirror.html"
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
