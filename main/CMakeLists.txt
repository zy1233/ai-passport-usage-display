# AI 用量看板应用。基线硬件测试 demo(demo_*.c、ui_pixel*.c)保留在仓库中供参考与 host 测试,
# 但不编入本应用固件。
idf_component_register(
    SRCS "main.c"
         "usage_proto.c"
         "usage_nav.c"
         "usage_ble.c"
         "usage_ui.c"
    INCLUDE_DIRS "."
    REQUIRES bsp bt esp_hw_support esp_timer nvs_flash
)

# 中文界面字库:思源黑体 SC 子集,由 tools/gen_usage_fonts.py 生成(见 assets/README.md)。
target_sources(${COMPONENT_LIB} PRIVATE
    "${CMAKE_CURRENT_LIST_DIR}/../assets/fonts/usage_cjk_14.c"
    "${CMAKE_CURRENT_LIST_DIR}/../assets/fonts/usage_cjk_20.c"
)
