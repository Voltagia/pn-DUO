// SPDX-FileCopyrightText: Copyright 2026 Emu Native
// SPDX-License-Identifier: GPL-3.0-or-later

// The own frame generation chain: the same interface as lsfg_chain (lsfg/lsfg.h),
// with our own shaders instead of the user's Lossless.dll. Stage 2 adds the
// block motion search and the still mask (shared); generate is still a no-op
// and no frames are generated.
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef VK_VERSION_1_0
enum { FG_LEVELS = 3, FG_MAX_GENERATIONS = 3 };
typedef struct fg_chain fg_chain;
// A chain image worth looking at (DM_LSFG_DUMP, vka_framegen.c): the inputs and
// the luma pyramid, the motion fields and the still mask, in GENERAL layout
typedef struct { VkImage img; VkExtent2D ext; VkFormat fmt; const char *name; } fg_dbg_img;
// The chain for frames of extent ext (RGBA8 UNORM inputs)
fg_chain *fg_chain_new(VkExtent2D ext);
void fg_chain_free(fg_chain *c);   // the GPU must be done with it
VkImage fg_chain_input(fg_chain *c, uint64_t count);   // the image game frame count is copied into (GENERAL layout)
void fg_chain_shared(fg_chain *c, VkCommandBuffer cb, uint64_t count);                            // the luma pyramid, motion search and still mask of frame count
void fg_chain_generate(fg_chain *c, VkCommandBuffer cb, uint64_t count, size_t ngen, size_t gen);  // stage 2: no-op
int fg_chain_debug_images(fg_chain *c, fg_dbg_img *out, int max);
#endif
