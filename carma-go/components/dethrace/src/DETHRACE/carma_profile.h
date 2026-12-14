#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    CARMA_PASS_CLEAR,
    CARMA_PASS_BACKGROUND,
    CARMA_PASS_SHADOWS,
    CARMA_PASS_MIRROR,
    CARMA_PASS_HUD,
    CARMA_PASS_SCENE_SETUP,
    CARMA_PASS_SCENE_ACTORS,
    CARMA_PASS_SCENE_TRACK,
    CARMA_PASS_SCENE_DEPTH_SKY,
    CARMA_PASS_SCENE_PARTICLES,
    CARMA_PASS_SCENE_FINISH,
    CARMA_PASS_SIM_PHYSICS,
    CARMA_PASS_SIM_FORCE,
    CARMA_PASS_SIM_WALL,
    CARMA_PASS_SIM_PAIRS,
    CARMA_PASS_SIM_OPPONENTS,
    CARMA_PASS_SIM_PEDESTRIANS,
    CARMA_PASS_SCALE,
    CARMA_PASS_COUNT,
} carma_render_pass_t;

typedef enum {
    CARMA_RASTER_ACTORS,
    CARMA_RASTER_TRACK,
    CARMA_RASTER_NONE,
} carma_raster_pass_t;

typedef struct {
    uint64_t cycles;
    unsigned triangles;
    unsigned faces, groups, empty_groups;
} carma_raster_sample_t;

extern carma_raster_sample_t *carma_profile_active_raster;
void carma_profile_raster_pass(carma_raster_pass_t pass);
bool carma_profile_actor_active(void);
extern bool carma_profile_enabled;

void carma_profile_reset(void);
void carma_profile_begin_frame(int64_t now);
void carma_profile_begin_render(void);
void carma_profile_end_render(void);
void carma_profile_end_frame(int64_t now);
int64_t carma_profile_begin_present(void);
void carma_profile_end_copy(int64_t start);
void carma_profile_end_present(int64_t start);
void carma_profile_drop_present(void);
void carma_profile_end_display_wait(int64_t start);
int64_t carma_profile_begin_pass(void);
void carma_profile_end_pass(carma_render_pass_t pass, int64_t start);
int64_t carma_profile_checkpoint(carma_render_pass_t pass, int64_t start);
void carma_profile_viewport(unsigned width, unsigned height);

bool carma_optimized_actor_span_enabled(void);
bool carma_profile_track_active(void);
void carma_profile_track_triangle(uint32_t setup, bool affine);
void carma_profile_depth_sample(unsigned pixels, unsigned rejected);
