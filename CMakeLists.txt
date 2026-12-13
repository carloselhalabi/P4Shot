# ESP-IDF component. Put this folder in your project's components/ directory
# (or add it with EXTRA_COMPONENT_DIRS) and #include "P4Shot.h".
idf_component_register(
    SRCS "src/P4Shot.cpp"
    INCLUDE_DIRS "src"
    REQUIRES esp_lcd esp_timer
)
