#pragma once

#include "organism_engine.h"

typedef struct organism_fx organism_fx_t;

/* Internal, pure-C renderers for the additional Organism scenes. */
organism_fx_t *organism_fx_create(int width, int height, bool rotate_180,
                                  uint32_t seed, organism_alloc_fn alloc,
                                  organism_free_fn free);
void organism_fx_destroy(organism_fx_t *fx);
/* Copied; NULL or a zeroed runner renders on the calling task only. */
void organism_fx_set_parallel(organism_fx_t *fx,
                              const organism_parallel_t *parallel);
void organism_fx_reset(organism_fx_t *fx, organism_visual_t visual);
void organism_fx_render(organism_fx_t *fx, const organism_audio_t *audio,
                        const organism_touch_t *touch, uint16_t *dst);
