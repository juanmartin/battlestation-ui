#pragma once

#include "organism_engine.h"

typedef struct organism_audio_fx organism_audio_fx_t;

/* Internal oscilloscope/spectrum/stereo/modal Organism scenes. */
organism_audio_fx_t *organism_audio_fx_create(int width, int height,
                                              bool rotate_180,
                                              organism_alloc_fn alloc,
                                              organism_free_fn free);
void organism_audio_fx_destroy(organism_audio_fx_t *fx);
/* Copied; NULL or a zeroed runner renders on the calling task only. */
void organism_audio_fx_set_parallel(organism_audio_fx_t *fx,
                                    const organism_parallel_t *parallel);
void organism_audio_fx_reset(organism_audio_fx_t *fx, organism_visual_t visual);
/* See organism_engine_set_half_ticks(); 2 by default. */
void organism_audio_fx_set_half_ticks(organism_audio_fx_t *fx, int half_ticks);
/* See organism_engine_mark_overlay(). */
void organism_audio_fx_mark_overlay(organism_audio_fx_t *fx,
                                    const uint16_t *frame, int y0, int y1);
void organism_audio_fx_render(organism_audio_fx_t *fx,
                              const organism_audio_t *audio,
                              const organism_touch_t *touch,
                              const organism_params_t *params,
                              uint16_t *dst, const uint16_t *src);
