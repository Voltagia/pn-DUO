// SPDX-FileCopyrightText: Copyright 2026 Emu Native
// SPDX-License-Identifier: GPL-3.0-or-later

// The own frame generation chain: our own motion-search frame generation, written
// from scratch (same idea as Lemon FG: a luma pyramid, a block motion search and a
// warp), with no Lossless Scaling code and no DLL. Stage 3 adds the warp: per game
// frame, the generated frames between the previous and the current frame, sampled
// along the block motion (fg_generate.comp), still blocks unwarped. The interface
// mirrors lsfg_chain (lsfg/lsfg.h): vka_framegen.c drives either chain.
// Peanuts Native DUO: the block search's level-0 vectors are refined to about half a
// pixel on a 1/2-size luma, both ways (fg_refine.comp), cleaned by a 3x3 median
// (fg_smooth.comp) and checked for a scene cut (fg_cut.comp); the warp
// (fg_generate.comp) reads them bilinearly, picks still / forward / backward per
// pixel and weighs each end by whether the two fields agree there. The block still
// mask (fg_still.comp) is gone: the warp's per-pixel still choice does its job.
#if defined(__ANDROID__)
#include "../vka.h"
#include "fg_chain.h"
#include "fg_luma_spv.h"
#include "fg_search_spv.h"
#include "fg_refine_spv.h"
#include "fg_smooth_spv.h"
#include "fg_cut_spv.h"
#include "fg_generate_spv.h"
#include <stdlib.h>
#include <string.h>

#define FG_FORMAT VK_FORMAT_R8G8B8A8_UNORM
#define FG_LUMA_FORMAT VK_FORMAT_R8_UNORM
#define FG_MOTION_FORMAT VK_FORMAT_R16G16B16A16_SFLOAT   // (x, y, sad, 1): in the device check of vka_framegen.c
enum { FG_SLOTS = 2, FG_SETS = FG_LEVELS * FG_SLOTS };
// A motion block is 4x4 luma texels at level 0 (16x16 frame pixels); the motion
// images are one texel per block. Images: two input frames, their luma pyramids and
// 1/2-size lumas, this pair's and the previous pair's motion per level, the refined
// and the cleaned fields (forward, backward), and the 1x1 scene cut value
enum { FG_NIMG = FG_SLOTS * (2 + FG_LEVELS) + 2 * FG_LEVELS + 4 + 1, FG_BLOCK = 4 };
// Descriptor sets: luma (pyramid and 1/2-size) per slot, search per (level, slot),
// refine per (direction, slot), smooth per direction, cut, generate per (slot, generation)
enum { FG_NSETS = FG_SETS + FG_SLOTS + FG_LEVELS * FG_SLOTS + 2 * FG_SLOTS + 2 + 1 + FG_SLOTS * FG_MAX_GENERATIONS };

typedef struct { VkImage img; VkDeviceMemory mem; VkImageView view; VkExtent2D ext; VkFormat fmt; } fimg;
typedef struct { VkDescriptorSetLayout dsl; VkPipelineLayout pl; VkPipeline pipe; } fpass;

struct fg_chain {
    int bad;
    VkDescriptorPool pool; VkCommandPool cpool;
    VkSampler samp;
    fpass luma_pass;
    VkDescriptorSet luma_sets[FG_LEVELS][FG_SLOTS];
    fpass search_pass;
    VkDescriptorSet search_sets[FG_LEVELS][FG_SLOTS];   // [level][this frame's slot]
    VkDescriptorSet lumah_sets[FG_SLOTS];
    fpass refine_pass;
    VkDescriptorSet refine_sets[2][FG_SLOTS];   // [direction][this frame's slot]
    fpass smooth_pass;
    VkDescriptorSet smooth_sets[2];   // [direction]
    fpass cut_pass;
    VkDescriptorSet cut_set;
    fpass gen_pass;
    VkDescriptorSet gen_sets[FG_SLOTS][FG_MAX_GENERATIONS];   // [this frame's slot][generation]
    VkImage gen_outs[FG_MAX_GENERATIONS];
    VkImageView gen_out_views[FG_MAX_GENERATIONS];
    fimg *frames[FG_SLOTS];
    fimg *luma[FG_SLOTS][FG_LEVELS];
    fimg *motion[FG_LEVELS];        // this frame pair's motion, per level
    fimg *motion_prev[FG_LEVELS];   // the previous pair's motion, per level
    fimg *lumah[FG_SLOTS];          // 1/2-size luma, for the refinement
    fimg *mref[2], *msm[2];         // refined and cleaned motion at the level-0 grid, frame pixels: [0] forward, [1] backward
    fimg *cut;                      // 1x1: the share of blocks that match nothing
    fimg imgs[FG_NIMG];
    int nimg;
    VkExtent2D ext;
};

// Entry points the replay's table (vka.h) does not carry
#define FG_FNS(X) X(vkDestroyPipeline) X(vkDestroyPipelineLayout) X(vkDestroyDescriptorSetLayout) X(vkDestroyDescriptorPool) X(vkDestroyCommandPool)
static struct { FG_FNS(VKA_DECL) } fk;
static int fk_load(void) {
    static int state;
    if (!state) {
        state = 1;
#define FK_LOAD(f) fk.f = (PFN_##f)vk.vkGetDeviceProcAddr(V.dev, #f); if (!fk.f) { VRED("fg: no %s", #f); state = -1; }
        FG_FNS(FK_LOAD)
#undef FK_LOAD
    }
    return state > 0;
}

static uint32_t groups(uint32_t size, uint32_t shift) { return (size + (1u << shift) - 1) >> shift; }
static VkExtent2D halve(VkExtent2D e) { return (VkExtent2D){(e.width + 1) >> 1, (e.height + 1) >> 1}; }
static VkExtent2D grid(VkExtent2D e) { return (VkExtent2D){(e.width + FG_BLOCK - 1) / FG_BLOCK, (e.height + FG_BLOCK - 1) / FG_BLOCK}; }   // motion/still grid of a luma level

// ---------- Resources ----------
static fimg *img_new(fg_chain *c, VkExtent2D ext, VkFormat fmt) {
    if (c->bad) return NULL;
    if (c->nimg >= FG_NIMG) { VRED("fg: more than %d images", FG_NIMG); c->bad = 1; return NULL; }
    fimg *im = &c->imgs[c->nimg++];
    im->ext = (VkExtent2D){ext.width ? ext.width : 1, ext.height ? ext.height : 1}; im->fmt = fmt;
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = fmt, .extent = {im->ext.width, im->ext.height, 1}, .mipLevels = 1, .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT};
    VkResult r = vk.vkCreateImage(V.dev, &ci, NULL, &im->img);
    VkMemoryRequirements mr = {0}; if (!r) vk.vkGetImageMemoryRequirements(V.dev, im->img, &mr);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0)};
    if (!r && ai.memoryTypeIndex == UINT32_MAX) r = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    if (!r) r = vk.vkAllocateMemory(V.dev, &ai, NULL, &im->mem);
    if (!r) r = vk.vkBindImageMemory(V.dev, im->img, im->mem, 0);
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = im->img, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = fmt, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    if (!r) r = vk.vkCreateImageView(V.dev, &vi, NULL, &im->view);
    if (r) { VRED("fg: image %ux%u format %d: %d", im->ext.width, im->ext.height, fmt, r); c->bad = 1; return NULL; }
    return im;
}

static VkSampler sampler_new(fg_chain *c) {
    VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_LINEAR, .minFilter = VK_FILTER_LINEAR, .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .maxLod = 0.0f};
    VkSampler s = VK_NULL_HANDLE;
    if (vk.vkCreateSampler(V.dev, &si, NULL, &s)) { VRED("fg: sampler"); c->bad = 1; }
    return s;
}

// A compute pass: one pipeline from the embedded SPIR-V, bindings 0..nbind-2
// combined samplers and binding nbind-1 a storage image, push constants of
// push_bytes (the pass's own struct, static-asserted at its dispatch)
typedef struct { int32_t src_w, src_h, dst_w, dst_h, mode; } fpush;
_Static_assert(sizeof(fpush) == 20, "luma push constants");
typedef struct { int32_t src_w, src_h, dst_w, dst_h, level, has_coarse; } fpush_search;
_Static_assert(sizeof(fpush_search) == 24, "search push constants");
typedef struct { int32_t src_w, src_h, grid_w, grid_h, dir; } fpush_refine;
_Static_assert(sizeof(fpush_refine) == 20, "refine push constants");
typedef struct { int32_t grid_w, grid_h; } fpush_smooth;
typedef struct { int32_t grid_w, grid_h; float bad; } fpush_cut;
typedef struct { int32_t src_w, src_h, grid_w, grid_h; float t; } fpush_generate;
_Static_assert(sizeof(fpush_generate) == 20, "generate push constants");
static void pass_new(fg_chain *c, fpass *p, const uint32_t *spv, size_t spv_bytes, int nbind, uint32_t push_bytes, const char *name) {
    if (c->bad) return;
    VkDescriptorSetLayoutBinding bs[8];
    for (int i = 0; i < nbind; i++) bs[i] = (VkDescriptorSetLayoutBinding){(uint32_t)i, i == nbind - 1 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = (uint32_t)nbind, .pBindings = bs};
    VkResult r = vk.vkCreateDescriptorSetLayout(V.dev, &dl, NULL, &p->dsl);
    VkPushConstantRange pc = {VK_SHADER_STAGE_COMPUTE_BIT, 0, push_bytes};
    VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &p->dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc};
    if (!r) r = vk.vkCreatePipelineLayout(V.dev, &li, NULL, &p->pl);
    VkShaderModule sm = VK_NULL_HANDLE;
    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = spv_bytes, .pCode = spv};
    if (!r) r = vk.vkCreateShaderModule(V.dev, &mi, NULL, &sm);
    VkComputePipelineCreateInfo pi = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = sm, .pName = "main"}, .layout = p->pl};
    if (!r) r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &pi, NULL, &p->pipe);
    if (sm) vk.vkDestroyShaderModule(V.dev, sm, NULL);
    if (r) { VRED("fg: %s pipeline: %d", name, r); c->bad = 1; }
}

static VkDescriptorSet set_new(fg_chain *c, const fpass *p) {
    if (c->bad) return VK_NULL_HANDLE;
    VkDescriptorSet s = VK_NULL_HANDLE;
    VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = c->pool, .descriptorSetCount = 1, .pSetLayouts = &p->dsl};
    VkResult r = vk.vkAllocateDescriptorSets(V.dev, &ai, &s);
    if (r) { VRED("fg: descriptor set: %d", r); c->bad = 1; }
    return s;
}

static void set_write(fg_chain *c, VkDescriptorSet s, VkSampler samp, VkImageView *srcs, int nsrc, VkImageView dst) {
    if (c->bad || !s) return;
    VkDescriptorImageInfo ii[8];
    VkWriteDescriptorSet w[8];
    for (int i = 0; i < nsrc; i++) {
        ii[i] = (VkDescriptorImageInfo){samp, srcs[i], VK_IMAGE_LAYOUT_GENERAL};
        w[i] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = s, .dstBinding = (uint32_t)i, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii[i]};
    }
    ii[nsrc] = (VkDescriptorImageInfo){VK_NULL_HANDLE, dst, VK_IMAGE_LAYOUT_GENERAL};
    w[nsrc] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = s, .dstBinding = (uint32_t)nsrc, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &ii[nsrc]};
    vk.vkUpdateDescriptorSets(V.dev, (uint32_t)(nsrc + 1), w, 0, NULL);
}

static void barrier(VkCommandBuffer cb, VkPipelineStageFlags src, VkAccessFlags sa, VkPipelineStageFlags dst, VkAccessFlags da) {
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = sa, .dstAccessMask = da};
    vk.vkCmdPipelineBarrier(cb, src, dst, 0, 1, &mb, 0, NULL, 0, NULL);
}
static void cbar(VkCommandBuffer cb) {   // one compute pass's writes before the next pass reads or overwrites them
    barrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
}

// ---------- The chain ----------
fg_chain *fg_chain_new(VkExtent2D ext, VkImage outs[FG_MAX_GENERATIONS], VkImageView out_views[FG_MAX_GENERATIONS]) {
    if (!fk_load()) return NULL;
    fg_chain *c = calloc(1, sizeof *c);
    if (!c) return NULL;
    c->ext = ext;
    for (int g = 0; g < FG_MAX_GENERATIONS; g++) { c->gen_outs[g] = outs[g]; c->gen_out_views[g] = out_views[g]; }

    // Descriptor pool and sampler: at most five samplers and one storage image per set
    VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 5 * FG_NSETS},
                                  {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, FG_NSETS}};
    VkDescriptorPoolCreateInfo pi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = FG_NSETS, .poolSizeCount = 2, .pPoolSizes = ps};
    if (vk.vkCreateDescriptorPool(V.dev, &pi, NULL, &c->pool)) { VRED("fg: descriptor pool"); c->bad = 1; }
    c->samp = sampler_new(c);

    // Inputs (the two most recent game frames) and their luma pyramids
    for (int s = 0; s < FG_SLOTS; s++) c->frames[s] = img_new(c, ext, FG_FORMAT);
    for (int s = 0; s < FG_SLOTS; s++) {
        VkExtent2D e = {(ext.width + 3) >> 2, (ext.height + 3) >> 2};
        for (int l = 0; l < FG_LEVELS; l++) {
            c->luma[s][l] = img_new(c, e, FG_LUMA_FORMAT);
            e = halve(e);
        }
        c->lumah[s] = img_new(c, halve(ext), FG_LUMA_FORMAT);
    }

    // This pair's and the previous pair's motion per level, and the still mask
    // (at the level-0 grid); the previous pair's motion starts at zero, so the
    // first frame's temporal predictors are still, not garbage
    if (!c->bad) for (int l = 0; l < FG_LEVELS; l++) {
        c->motion[l] = img_new(c, grid(c->luma[0][l]->ext), FG_MOTION_FORMAT);
        c->motion_prev[l] = img_new(c, grid(c->luma[0][l]->ext), FG_MOTION_FORMAT);
    }
    if (!c->bad) for (int d = 0; d < 2; d++) {
        c->mref[d] = img_new(c, grid(c->luma[0][0]->ext), FG_MOTION_FORMAT);
        c->msm[d] = img_new(c, grid(c->luma[0][0]->ext), FG_MOTION_FORMAT);
    }
    if (!c->bad) c->cut = img_new(c, (VkExtent2D){1, 1}, FG_MOTION_FORMAT);

    // Luma pass and one descriptor set per (level, slot)
    pass_new(c, &c->luma_pass, vka_fg_luma_comp, sizeof vka_fg_luma_comp, 2, sizeof(fpush), "luma");
    for (int s = 0; s < FG_SLOTS && !c->bad; s++) {
        for (int l = 0; l < FG_LEVELS; l++) {
            c->luma_sets[l][s] = set_new(c, &c->luma_pass);
            fimg *src = l == 0 ? c->frames[s] : c->luma[s][l - 1];
            VkImageView srcs[1] = {src ? src->view : VK_NULL_HANDLE};
            set_write(c, c->luma_sets[l][s], c->samp, srcs, 1, c->luma[s][l] ? c->luma[s][l]->view : VK_NULL_HANDLE);
        }
        c->lumah_sets[s] = set_new(c, &c->luma_pass);
        VkImageView srch[1] = {c->frames[s] ? c->frames[s]->view : VK_NULL_HANDLE};
        set_write(c, c->lumah_sets[s], c->samp, srch, 1, c->lumah[s] ? c->lumah[s]->view : VK_NULL_HANDLE);
    }

    // Search pass and one descriptor set per (level, this frame's slot): the
    // current and previous frame's luma, the coarser level's motion of this pair
    // (the coarsest level has none, so it reads the previous pair's motion and
    // the shader ignores it), the previous pair's motion, and this pair's motion
    pass_new(c, &c->search_pass, vka_fg_search_comp, sizeof vka_fg_search_comp, 5, sizeof(fpush_search), "search");
    for (int s = 0; s < FG_SLOTS && !c->bad; s++) {
        for (int l = 0; l < FG_LEVELS; l++) {
            c->search_sets[l][s] = set_new(c, &c->search_pass);
            fimg *coarse = l + 1 < FG_LEVELS ? c->motion[l + 1] : c->motion_prev[l];
            VkImageView srcs[4] = {c->luma[s][l] ? c->luma[s][l]->view : VK_NULL_HANDLE, c->luma[1 - s][l] ? c->luma[1 - s][l]->view : VK_NULL_HANDLE,
                                   coarse ? coarse->view : VK_NULL_HANDLE, c->motion_prev[l] ? c->motion_prev[l]->view : VK_NULL_HANDLE};
            set_write(c, c->search_sets[l][s], c->samp, srcs, 4, c->motion[l] ? c->motion[l]->view : VK_NULL_HANDLE);
        }
    }

    // Refine pass, per (direction, this frame's slot): forward matches the current
    // frame's blocks in the previous frame, backward the previous frame's in the
    // current one; both start from this pair's level-0 forward motion
    pass_new(c, &c->refine_pass, vka_fg_refine_comp, sizeof vka_fg_refine_comp, 4, sizeof(fpush_refine), "refine");
    for (int s = 0; s < FG_SLOTS && !c->bad; s++) for (int d = 0; d < 2; d++) {
        c->refine_sets[d][s] = set_new(c, &c->refine_pass);
        fimg *a = d == 0 ? c->lumah[s] : c->lumah[1 - s], *b = d == 0 ? c->lumah[1 - s] : c->lumah[s];
        VkImageView srcs[3] = {a ? a->view : VK_NULL_HANDLE, b ? b->view : VK_NULL_HANDLE, c->motion[0] ? c->motion[0]->view : VK_NULL_HANDLE};
        set_write(c, c->refine_sets[d][s], c->samp, srcs, 3, c->mref[d] ? c->mref[d]->view : VK_NULL_HANDLE);
    }
    // Smooth pass per direction, and the cut pass (the forward refined field's match errors)
    pass_new(c, &c->smooth_pass, vka_fg_smooth_comp, sizeof vka_fg_smooth_comp, 2, sizeof(fpush_smooth), "smooth");
    for (int d = 0; d < 2 && !c->bad; d++) {
        c->smooth_sets[d] = set_new(c, &c->smooth_pass);
        VkImageView srcs[1] = {c->mref[d] ? c->mref[d]->view : VK_NULL_HANDLE};
        set_write(c, c->smooth_sets[d], c->samp, srcs, 1, c->msm[d] ? c->msm[d]->view : VK_NULL_HANDLE);
    }
    pass_new(c, &c->cut_pass, vka_fg_cut_comp, sizeof vka_fg_cut_comp, 2, sizeof(fpush_cut), "cut");
    if (!c->bad) {
        c->cut_set = set_new(c, &c->cut_pass);
        VkImageView srcs[1] = {c->mref[0] ? c->mref[0]->view : VK_NULL_HANDLE};
        set_write(c, c->cut_set, c->samp, srcs, 1, c->cut ? c->cut->view : VK_NULL_HANDLE);
    }

    // Generate pass and one descriptor set per (this frame's slot, generation):
    // the previous and the current frame, the cleaned forward and backward fields,
    // the scene cut value, and the generation's output image
    pass_new(c, &c->gen_pass, vka_fg_generate_comp, sizeof vka_fg_generate_comp, 6, sizeof(fpush_generate), "generate");
    for (int s = 0; s < FG_SLOTS && !c->bad; s++) {
        for (int g = 0; g < FG_MAX_GENERATIONS; g++) {
            c->gen_sets[s][g] = set_new(c, &c->gen_pass);
            VkImageView srcs[5] = {c->frames[1 - s] ? c->frames[1 - s]->view : VK_NULL_HANDLE, c->frames[s] ? c->frames[s]->view : VK_NULL_HANDLE,
                                   c->msm[0] ? c->msm[0]->view : VK_NULL_HANDLE, c->msm[1] ? c->msm[1]->view : VK_NULL_HANDLE, c->cut ? c->cut->view : VK_NULL_HANDLE};
            set_write(c, c->gen_sets[s][g], c->samp, srcs, 5, c->gen_out_views[g]);
        }
    }

    // Every image in GENERAL layout, once (the outputs too)
    if (!c->bad) {
        VkCommandPoolCreateInfo cpi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = V.qf};
        VkCommandBuffer cb = VK_NULL_HANDLE;
        VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
        VkResult r = vk.vkCreateCommandPool(V.dev, &cpi, NULL, &c->cpool);
        cai.commandPool = c->cpool;
        if (!r) r = vk.vkAllocateCommandBuffers(V.dev, &cai, &cb);
        VkCommandBufferBeginInfo cbi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        if (!r) r = vk.vkBeginCommandBuffer(cb, &cbi);
        if (!r) {
            for (int i = 0; i < c->nimg; i++) vka_img_barrier(cb, c->imgs[i].img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
            for (int g = 0; g < FG_MAX_GENERATIONS; g++) vka_img_barrier(cb, c->gen_outs[g], VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
            // The motion and still images start at zero (still vectors, moving
            // mask) rather than undefined contents
            VkClearColorValue z = {{0.0f, 0.0f, 0.0f, 0.0f}};
            VkImageSubresourceRange rg = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            for (int l = 0; l < FG_LEVELS; l++) {
                if (c->motion[l]) vk.vkCmdClearColorImage(cb, c->motion[l]->img, VK_IMAGE_LAYOUT_GENERAL, &z, 1, &rg);
                if (c->motion_prev[l]) vk.vkCmdClearColorImage(cb, c->motion_prev[l]->img, VK_IMAGE_LAYOUT_GENERAL, &z, 1, &rg);
            }
            for (int d = 0; d < 2; d++) {
                if (c->mref[d]) vk.vkCmdClearColorImage(cb, c->mref[d]->img, VK_IMAGE_LAYOUT_GENERAL, &z, 1, &rg);
                if (c->msm[d]) vk.vkCmdClearColorImage(cb, c->msm[d]->img, VK_IMAGE_LAYOUT_GENERAL, &z, 1, &rg);
            }
            if (c->cut) vk.vkCmdClearColorImage(cb, c->cut->img, VK_IMAGE_LAYOUT_GENERAL, &z, 1, &rg);
            r = vk.vkEndCommandBuffer(cb);
        }
        VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb};
        if (!r) { pthread_mutex_lock(&V.qmu); r = vk.vkQueueSubmit(V.q, 1, &si, VK_NULL_HANDLE); pthread_mutex_unlock(&V.qmu); if (!r && !vka_queue_idle()) r = VK_TIMEOUT; }   // (vka_queue_idle: a CPU wait, so a gate holding the queue opens)
        if (r) { VRED("fg: layout setup: %d", r); c->bad = 1; }
    }
    if (c->bad) { fg_chain_free(c); return NULL; }
    VLOG("fg: own chain %ux%u: luma %ux%u, %ux%u, %ux%u; motion grids %ux%u, %ux%u, %ux%u; refined at 1/2 %ux%u", ext.width, ext.height,
         c->luma[0][0]->ext.width, c->luma[0][0]->ext.height, c->luma[0][1]->ext.width, c->luma[0][1]->ext.height,
         c->luma[0][2]->ext.width, c->luma[0][2]->ext.height,
         c->motion[0]->ext.width, c->motion[0]->ext.height, c->motion[1]->ext.width, c->motion[1]->ext.height,
         c->motion[2]->ext.width, c->motion[2]->ext.height, c->lumah[0]->ext.width, c->lumah[0]->ext.height);
    return c;
}

static void pass_free(fpass *p) {
    if (p->pipe) fk.vkDestroyPipeline(V.dev, p->pipe, NULL);
    if (p->pl) fk.vkDestroyPipelineLayout(V.dev, p->pl, NULL);
    if (p->dsl) fk.vkDestroyDescriptorSetLayout(V.dev, p->dsl, NULL);
}
void fg_chain_free(fg_chain *c) {
    if (!c) return;
    for (int i = 0; i < c->nimg; i++) {
        if (c->imgs[i].view) vk.vkDestroyImageView(V.dev, c->imgs[i].view, NULL);
        if (c->imgs[i].img) vk.vkDestroyImage(V.dev, c->imgs[i].img, NULL);
        if (c->imgs[i].mem) vk.vkFreeMemory(V.dev, c->imgs[i].mem, NULL);
    }
    pass_free(&c->luma_pass);
    pass_free(&c->search_pass);
    pass_free(&c->refine_pass);
    pass_free(&c->smooth_pass);
    pass_free(&c->cut_pass);
    pass_free(&c->gen_pass);
    if (c->pool) fk.vkDestroyDescriptorPool(V.dev, c->pool, NULL);
    if (c->cpool) fk.vkDestroyCommandPool(V.dev, c->cpool, NULL);
    if (c->samp) vk.vkDestroySampler(V.dev, c->samp, NULL);
    free(c);
}

VkImage fg_chain_input(fg_chain *c, uint64_t count) { return c->frames[count % FG_SLOTS]->img; }
int fg_chain_debug_images(fg_chain *c, fg_dbg_img *out, int max) {
    const fimg *l[15] = {c->frames[0], c->frames[1], c->lumah[0], c->lumah[1], c->luma[0][0], c->luma[1][0],
                         c->motion[0], c->motion[1], c->motion[2], c->mref[0], c->mref[1], c->msm[0], c->msm[1], c->motion_prev[0], c->cut};
    static const char *nm[15] = {"in0", "in1", "lumah0", "lumah1", "luma0_0", "luma1_0",
                                 "motion0", "motion1", "motion2", "refined_fwd", "refined_bwd", "clean_fwd", "clean_bwd", "motion_prev0", "cut"};
    int n = 0;
    for (int i = 0; i < 15 && n < max; i++) if (l[i]) out[n++] = (fg_dbg_img){l[i]->img, l[i]->ext, l[i]->fmt, nm[i]};
    return n;
}

// The shared work of frame count: the luma pyramid of this slot, then the
// motion search coarse to fine and the still mask. The first frame compares
// against the other slot's luma, which nothing has written yet; its motion and
// mask are meaningless for one frame and nothing is generated from them
void fg_chain_shared(fg_chain *c, VkCommandBuffer cb, uint64_t count) {
    unsigned slot = (unsigned)(count % FG_SLOTS);
    barrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    for (int l = 0; l < FG_LEVELS; l++) {
        fimg *src = l == 0 ? c->frames[slot] : c->luma[slot][l - 1];
        fimg *dst = c->luma[slot][l];
        if (l) cbar(cb);
        fpush pc = {(int32_t)src->ext.width, (int32_t)src->ext.height, (int32_t)dst->ext.width, (int32_t)dst->ext.height, l == 0 ? 0 : 1};
        vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, c->luma_pass.pipe);
        vk.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, c->luma_pass.pl, 0, 1, &c->luma_sets[l][slot], 0, NULL);
        vk.vkCmdPushConstants(cb, c->luma_pass.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
        vk.vkCmdDispatch(cb, groups(dst->ext.width, 3), groups(dst->ext.height, 3), 1);
    }
    {   fimg *dst = c->lumah[slot];   // the 1/2-size luma, from the frame (no barrier: it reads only the frame)
        fpush pc = {(int32_t)c->frames[slot]->ext.width, (int32_t)c->frames[slot]->ext.height, (int32_t)dst->ext.width, (int32_t)dst->ext.height, 2};
        vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, c->luma_pass.pipe);
        vk.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, c->luma_pass.pl, 0, 1, &c->lumah_sets[slot], 0, NULL);
        vk.vkCmdPushConstants(cb, c->luma_pass.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
        vk.vkCmdDispatch(cb, groups(dst->ext.width, 3), groups(dst->ext.height, 3), 1);
    }
    // The motion search, coarsest level first so each level reads the motion
    // the level above just wrote
    for (int l = FG_LEVELS - 1; l >= 0; l--) {
        cbar(cb);
        fimg *dst = c->motion[l];
        fpush_search pc = {(int32_t)c->luma[slot][l]->ext.width, (int32_t)c->luma[slot][l]->ext.height,
                           (int32_t)dst->ext.width, (int32_t)dst->ext.height, l, l + 1 < FG_LEVELS ? 1 : 0};
        vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, c->search_pass.pipe);
        vk.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, c->search_pass.pl, 0, 1, &c->search_sets[l][slot], 0, NULL);
        vk.vkCmdPushConstants(cb, c->search_pass.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
        vk.vkCmdDispatch(cb, groups(dst->ext.width, 3), groups(dst->ext.height, 3), 1);
    }
    // The refinement both ways, then the clean-up of both fields and the scene cut check
    cbar(cb);
    for (int d = 0; d < 2; d++) {
        fimg *dst = c->mref[d];
        fpush_refine pc = {(int32_t)c->lumah[slot]->ext.width, (int32_t)c->lumah[slot]->ext.height, (int32_t)dst->ext.width, (int32_t)dst->ext.height, d};
        vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, c->refine_pass.pipe);
        vk.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, c->refine_pass.pl, 0, 1, &c->refine_sets[d][slot], 0, NULL);
        vk.vkCmdPushConstants(cb, c->refine_pass.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
        vk.vkCmdDispatch(cb, groups(dst->ext.width, 3), groups(dst->ext.height, 3), 1);
    }
    cbar(cb);
    for (int d = 0; d < 2; d++) {
        fimg *dst = c->msm[d];
        fpush_smooth pc = {(int32_t)dst->ext.width, (int32_t)dst->ext.height};
        vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, c->smooth_pass.pipe);
        vk.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, c->smooth_pass.pl, 0, 1, &c->smooth_sets[d], 0, NULL);
        vk.vkCmdPushConstants(cb, c->smooth_pass.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
        vk.vkCmdDispatch(cb, groups(dst->ext.width, 3), groups(dst->ext.height, 3), 1);
    }
    {   fpush_cut pc = {(int32_t)c->mref[0]->ext.width, (int32_t)c->mref[0]->ext.height, 0.10f};   // (reads mref, written before the barrier above)
        vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, c->cut_pass.pipe);
        vk.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, c->cut_pass.pl, 0, 1, &c->cut_set, 0, NULL);
        vk.vkCmdPushConstants(cb, c->cut_pass.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
        vk.vkCmdDispatch(cb, 1, 1, 1);
    }
    // This pair's motion becomes the previous pair's for the next frame
    barrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
    for (int l = 0; l < FG_LEVELS; l++) {
        VkImageCopy cp = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0},
                          {c->motion[l]->ext.width, c->motion[l]->ext.height, 1}};
        vk.vkCmdCopyImage(cb, c->motion[l]->img, VK_IMAGE_LAYOUT_GENERAL, c->motion_prev[l]->img, VK_IMAGE_LAYOUT_GENERAL, 1, &cp);
    }
    barrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
}

// Generation gen of ngen between frames count - 1 and count, into outs[gen]:
// the warp at time (gen + 1) / (ngen + 1) (gen 0 is the earliest, shown first),
// per pixel still, forward or backward motion. The fields and the cut value are this
// pair's, written by fg_chain_shared just before this in the same command buffer
void fg_chain_generate(fg_chain *c, VkCommandBuffer cb, uint64_t count, size_t ngen, size_t gen) {
    unsigned slot = (unsigned)(count % FG_SLOTS);
    cbar(cb);   // shared's field and cut writes before the warp reads them
    fpush_generate pc = {(int32_t)c->ext.width, (int32_t)c->ext.height,
                         (int32_t)c->msm[0]->ext.width, (int32_t)c->msm[0]->ext.height,
                         (float)(gen + 1) / (float)(ngen + 1)};
    vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, c->gen_pass.pipe);
    vk.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, c->gen_pass.pl, 0, 1, &c->gen_sets[slot][gen], 0, NULL);
    vk.vkCmdPushConstants(cb, c->gen_pass.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
    vk.vkCmdDispatch(cb, groups(c->ext.width, 3), groups(c->ext.height, 3), 1);
}
#endif
