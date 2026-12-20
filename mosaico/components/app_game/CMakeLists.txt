idf_component_register(
    SRCS "app_game.c" "music_protocol.c" "music_glyphs.c"
    INCLUDE_DIRS "include")
target_compile_definitions(${COMPONENT_LIB} PRIVATE RAYLIB_LITE_GAME_NATIVE=1)
