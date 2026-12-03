idf_component_register(SRCS "main.c" INCLUDE_DIRS "." REQUIRES esp_lcd esp_driver_i2c esp_driver_ledc esp_driver_gpio esp_timer esp_hw_support esp_mm esp_lcd_st7703 esp_lcd_jd9365 panel_probe)
target_compile_definitions(${COMPONENT_LIB} PRIVATE DUAL=1)
