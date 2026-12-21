// SPDX-License-Identifier: Apache-2.0
/* The Engine supplies app_main and startup order. This file only selects our
 * application adapter. Use its public header for the Host source-list runner. */
#include "../components/app_game_runtime/include/app_game_runtime.h"

#ifdef RAYLIB_LITE_GAME_NATIVE
#include "raylib_lite_example_board.h"

void raylib_lite_example_game_board_config(raylib_lite_example_board_config_t *config)
{
    if (!config) return;
    /* MosaicoDeck does not use the BMI270 IMU; skipping its I2C firmware upload
     * and 50 Hz polling task speeds up cold boot / deep-sleep wake and cuts power. */
    *config = (raylib_lite_example_board_config_t){
        .touch_points = 1,
        .enable_imu = false,
        .imu_sample_ms = 0,
        .drawbuf_lines = 34,
        .drawbuf_count = 2,
    };
}
#endif

const raylib_lite_game_module_v1_t *raylib_lite_game_module_v1(void)
{
    return app_game_runtime_module();
}
