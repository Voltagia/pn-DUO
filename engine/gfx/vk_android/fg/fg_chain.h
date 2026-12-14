// SPDX-FileCopyrightText: Copyright 2026 Emu Native
// SPDX-License-Identifier: GPL-3.0-or-later

// The own frame generation chain: the same interface as lsfg_chain (lsfg/lsfg.h),
// with our own shaders instead of the user's Lossless.dll. Stage 3 generates
// frames: the warp between the previous and the current frame, along the block
// motion, still blocks unwarped.
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef VK_VERSION_1_0
enum { FG_LEVELS = 3, FG_MAX_GENERATIONS = 3 };
typedef struct fg_chain fg_chain;
// A chain image worth looking at (DM_LSFG_DUMP, vka_framegen.c): the inputs and
// the luma pyramid, the motion fields and the still mask, in GENERAL layout
typedef struct { VkImage img; VkExtent2D ext; VkFormat fmt; const char *name; } fg_dbg_img;
// The chain for frames of extent ext (RGBA8 UNORM inputs); outs[g] are the images generation g writes (storage, RGBA8)
fg_chain *fg_chain_new(VkExtent2D ext, VkImage outs[FG_MAX_GENERATIONS], VkImageView out_views[FG_MAX_GENERATIONS]);
void fg_chain_free(fg_chain *c);   // the GPU must be done with it
VkImage fg_chain_input(fg_chain *c, uint64_t count);   // the image game frame count is copied into (GENERAL layout)
void fg_chain_shared(fg_chain *c, VkCommandBuffer cb, uint64_t count);                            // the luma pyramid, motion search and still mask of frame count
void fg_chain_generate(fg_chain *c, VkCommandBuffer cb, uint64_t count, size_t ngen, size_t gen);  // generation gen of ngen between frames count - 1 and count, into outs[gen]
// DUO: the steps of a timed frame (DM_FG_STEPS, vka_framegen.c), in recording order; a mark goes after each one
enum { FG_STEP_INPUT, FG_STEP_THUMB, FG_STEP_LUMA, FG_STEP_SEARCH, FG_STEP_STILL, FG_STEP_COPIES, FG_STEP_GENERATE, FG_STEP_N };
extern int vka_fg_step_on;   // the frame being recorded is a timed one (present thread)
void vka_fg_step(VkCommandBuffer cb, int step);
int fg_chain_debug_images(fg_chain *c, fg_dbg_img *out, int max);
#endif
