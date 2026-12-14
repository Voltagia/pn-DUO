// SPDX-FileCopyrightText: Copyright 2026 Emu Native
// SPDX-License-Identifier: GPL-3.0-or-later

// The own frame generation chain: our own motion-search frame generation, written
// from scratch (same idea as Lemon FG: a luma pyramid, a block motion search and a
// warp), with no Lossless Scaling code and no DLL. Stage 3 adds the warp: per game
// frame, the generated frames between the previous and the current frame, sampled
// along the block motion (fg_generate.comp), still blocks unwarped. The interface
// mirrors lsfg_chain (lsfg/lsfg.h): vka_framegen.c drives either chain.
#if defined(__ANDROID__)
#include "../vka.h"
#include "fg_chain.h"
#include "fg_luma_spv.h"
#include "fg_search_spv.h"
#include "fg_still_spv.h"
#include "fg_generate_spv.h"
#include <stdlib.h>
#include <string.h>

#define FG_FORMAT VK_FORMAT_R8G8B8A8_UNORM
#define FG_LUMA_FORMAT VK_FORMAT_R8_UNORM
#define FG_MOTION_FORMAT VK_FORMAT_R16G16B16A16_SFLOAT   // (x, y, sad, 1): in the device check of vka_framegen.c
#define FG_STILL_FORMAT VK_FORMAT_R8_UNORM
// Mean absolute luma difference below which a level-0 block is still: the
// still mask's threshold, shared with the search's still early-out so the two
// can never drift apart. A first cut to tune on the phone
#define FG_STILL_SAD 0.02f
enum { FG_SLOTS = 2, FG_SETS = FG_LEVELS * FG_SLOTS };
// A motion block is 4x4 luma texels; the motion and still images are one texel
// per block. Images: two input frames and their luma pyramids, this pair's and
// the previous pair's motion per level, and the still mask
enum { FG_NIMG = FG_SLOTS * (1 + FG_LEVELS) + 2 * FG_LEVELS + 1, FG_BLOCK = 4 };
// Descriptor sets: the luma sets, one search set per (level, slot parity) and
// one still set per slot parity (the search and still read this frame's and the
// previous frame's luma, so the sets are per parity), and one generate set per
// (slot parity, generation) (which input is the previous frame, and which
// output the generation writes)
enum { FG_NSETS = FG_SETS + FG_LEVELS * FG_SLOTS + FG_SLOTS + FG_SLOTS * FG_MAX_GENERATIONS };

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
    fpass still_pass;
    VkDescriptorSet still_sets[FG_SLOTS];   // [this frame's slot]
    fpass gen_pass;
    VkDescriptorSet gen_sets[FG_SLOTS][FG_MAX_GENERATIONS];   // [this frame's slot][generation]
    VkImage gen_outs[FG_MAX_GENERATIONS];
    VkImageView gen_out_views[FG_MAX_GENERATIONS];
    fimg *frames[FG_SLOTS];
    fimg *luma[FG_SLOTS][FG_LEVELS];
    fimg *motion[FG_LEVELS];        // this frame pair's motion, per level
    fimg *motion_prev[FG_LEVELS];   // the previous pair's motion, per level
    fimg *still;                    // this pair's still mask, at the level-0 grid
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
typedef struct { int32_t src_w, src_h, dst_w, dst_h, level, has_coarse; float still_sad, early_sad; } fpush_search;
_Static_assert(sizeof(fpush_search) == 32, "search push constants");
typedef struct { int32_t src_w, src_h, dst_w, dst_h; float thresh; } fpush_still;
_Static_assert(sizeof(fpush_still) == 20, "still push constants");
typedef struct { int32_t src_w, src_h, grid_w, grid_h; float t, sad_lo, sad_hi, ghost; } fpush_generate;
_Static_assert(sizeof(fpush_generate) == 32, "generate push constants");
static void pass_new(fg_chain *c, fpass *p, const uint32_t *spv, size_t spv_bytes, int nbind, uint32_t push_bytes, const char *name) {
    if (c->bad) return;
    VkDescriptorSetLayoutBinding bs[5];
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
    VkDescriptorImageInfo ii[5];
    VkWriteDescriptorSet w[5];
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

    // Descriptor pool and sampler: one sampler per luma set, four per search
    // set, two per still set, four per generate set; one storage image per set
    VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, FG_SETS + 4 * FG_LEVELS * FG_SLOTS + 2 * FG_SLOTS + 4 * FG_SLOTS * FG_MAX_GENERATIONS},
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
    }

    // This pair's and the previous pair's motion per level, and the still mask
    // (at the level-0 grid); the previous pair's motion starts at zero, so the
    // first frame's temporal predictors are still, not garbage
    if (!c->bad) for (int l = 0; l < FG_LEVELS; l++) {
        c->motion[l] = img_new(c, grid(c->luma[0][l]->ext), FG_MOTION_FORMAT);
        c->motion_prev[l] = img_new(c, grid(c->luma[0][l]->ext), FG_MOTION_FORMAT);
    }
    if (!c->bad) c->still = img_new(c, grid(c->luma[0][0]->ext), FG_STILL_FORMAT);

    // Luma pass and one descriptor set per (level, slot)
    pass_new(c, &c->luma_pass, vka_fg_luma_comp, sizeof vka_fg_luma_comp, 2, sizeof(fpush), "luma");
    for (int s = 0; s < FG_SLOTS && !c->bad; s++) {
        for (int l = 0; l < FG_LEVELS; l++) {
            c->luma_sets[l][s] = set_new(c, &c->luma_pass);
            fimg *src = l == 0 ? c->frames[s] : c->luma[s][l - 1];
            VkImageView srcs[1] = {src ? src->view : VK_NULL_HANDLE};
            set_write(c, c->luma_sets[l][s], c->samp, srcs, 1, c->luma[s][l] ? c->luma[s][l]->view : VK_NULL_HANDLE);
        }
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

    // Still pass and one descriptor set per this frame's slot: the current and
    // previous frame's level-0 luma, and the still mask
    pass_new(c, &c->still_pass, vka_fg_still_comp, sizeof vka_fg_still_comp, 3, sizeof(fpush_still), "still");
    for (int s = 0; s < FG_SLOTS && !c->bad; s++) {
        c->still_sets[s] = set_new(c, &c->still_pass);
        VkImageView srcs[2] = {c->luma[s][0] ? c->luma[s][0]->view : VK_NULL_HANDLE, c->luma[1 - s][0] ? c->luma[1 - s][0]->view : VK_NULL_HANDLE};
        set_write(c, c->still_sets[s], c->samp, srcs, 2, c->still ? c->still->view : VK_NULL_HANDLE);
    }

    // Generate pass and one descriptor set per (this frame's slot, generation):
    // the previous and the current frame, this pair's level-0 motion and the
    // still mask, and the generation's output image
    pass_new(c, &c->gen_pass, vka_fg_generate_comp, sizeof vka_fg_generate_comp, 5, sizeof(fpush_generate), "generate");
    for (int s = 0; s < FG_SLOTS && !c->bad; s++) {
        for (int g = 0; g < FG_MAX_GENERATIONS; g++) {
            c->gen_sets[s][g] = set_new(c, &c->gen_pass);
            VkImageView srcs[4] = {c->frames[1 - s] ? c->frames[1 - s]->view : VK_NULL_HANDLE, c->frames[s] ? c->frames[s]->view : VK_NULL_HANDLE,
                                   c->motion[0] ? c->motion[0]->view : VK_NULL_HANDLE, c->still ? c->still->view : VK_NULL_HANDLE};
            set_write(c, c->gen_sets[s][g], c->samp, srcs, 4, c->gen_out_views[g]);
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
            if (c->still) vk.vkCmdClearColorImage(cb, c->still->img, VK_IMAGE_LAYOUT_GENERAL, &z, 1, &rg);
            r = vk.vkEndCommandBuffer(cb);
        }
        VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb};
        if (!r) { pthread_mutex_lock(&V.qmu); r = vk.vkQueueSubmit(V.q, 1, &si, VK_NULL_HANDLE); pthread_mutex_unlock(&V.qmu); if (!r && !vka_queue_idle()) r = VK_TIMEOUT; }   // (vka_queue_idle: a CPU wait, so a gate holding the queue opens)
        if (r) { VRED("fg: layout setup: %d", r); c->bad = 1; }
    }
    if (c->bad) { fg_chain_free(c); return NULL; }
    VLOG("fg: own chain %ux%u: luma %ux%u, %ux%u, %ux%u; motion grids %ux%u, %ux%u, %ux%u; still %ux%u", ext.width, ext.height,
         c->luma[0][0]->ext.width, c->luma[0][0]->ext.height, c->luma[0][1]->ext.width, c->luma[0][1]->ext.height,
         c->luma[0][2]->ext.width, c->luma[0][2]->ext.height,
         c->motion[0]->ext.width, c->motion[0]->ext.height, c->motion[1]->ext.width, c->motion[1]->ext.height,
         c->motion[2]->ext.width, c->motion[2]->ext.height, c->still->ext.width, c->still->ext.height);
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
    pass_free(&c->still_pass);
    pass_free(&c->gen_pass);
    if (c->pool) fk.vkDestroyDescriptorPool(V.dev, c->pool, NULL);
    if (c->cpool) fk.vkDestroyCommandPool(V.dev, c->cpool, NULL);
    if (c->samp) vk.vkDestroySampler(V.dev, c->samp, NULL);
    free(c);
}

VkImage fg_chain_input(fg_chain *c, uint64_t count) { return c->frames[count % FG_SLOTS]->img; }
int fg_chain_debug_images(fg_chain *c, fg_dbg_img *out, int max) {
    const fimg *l[15] = {c->frames[0], c->frames[1], c->luma[0][0], c->luma[0][1], c->luma[0][2], c->luma[1][0], c->luma[1][1], c->luma[1][2],
                         c->motion[0], c->motion[1], c->motion[2], c->motion_prev[0], c->motion_prev[1], c->motion_prev[2], c->still};
    static const char *nm[15] = {"in0", "in1", "luma0_0", "luma0_1", "luma0_2", "luma1_0", "luma1_1", "luma1_2",
                                 "motion0", "motion1", "motion2", "motion_prev0", "motion_prev1", "motion_prev2", "still"};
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
    if (vka_fg_step_on) vka_fg_step(cb, FG_STEP_LUMA);   // DUO: DM_FG_STEPS
    // The motion search, coarsest level first so each level reads the motion
    // the level above just wrote. early_sad is the search's predictor
    // early-out on mean SAD per texel (fg_search.comp): half the still
    // threshold, well under the warp's confidence ramp (0.03..0.10 below);
    // 0 disables it for A/B. A first cut to tune on the phone
    for (int l = FG_LEVELS - 1; l >= 0; l--) {
        cbar(cb);
        fimg *dst = c->motion[l];
        fpush_search pc = {(int32_t)c->luma[slot][l]->ext.width, (int32_t)c->luma[slot][l]->ext.height,
                           (int32_t)dst->ext.width, (int32_t)dst->ext.height, l, l + 1 < FG_LEVELS ? 1 : 0, FG_STILL_SAD, 0.01f};
        vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, c->search_pass.pipe);
        vk.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, c->search_pass.pl, 0, 1, &c->search_sets[l][slot], 0, NULL);
        vk.vkCmdPushConstants(cb, c->search_pass.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
        vk.vkCmdDispatch(cb, groups(dst->ext.width, 3), groups(dst->ext.height, 3), 1);
    }
    if (vka_fg_step_on) vka_fg_step(cb, FG_STEP_SEARCH);   // DUO
    // The still mask, from this frame's and the previous frame's level-0 luma
    cbar(cb);
    {   fimg *dst = c->still;
        fpush_still pc = {(int32_t)c->luma[slot][0]->ext.width, (int32_t)c->luma[slot][0]->ext.height,
                          (int32_t)dst->ext.width, (int32_t)dst->ext.height, FG_STILL_SAD};
        vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, c->still_pass.pipe);
        vk.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, c->still_pass.pl, 0, 1, &c->still_sets[slot], 0, NULL);
        vk.vkCmdPushConstants(cb, c->still_pass.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
        vk.vkCmdDispatch(cb, groups(dst->ext.width, 3), groups(dst->ext.height, 3), 1);
    }
    if (vka_fg_step_on) vka_fg_step(cb, FG_STEP_STILL);   // DUO
    // This pair's motion becomes the previous pair's for the next frame
    barrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
    for (int l = 0; l < FG_LEVELS; l++) {
        VkImageCopy cp = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0},
                          {c->motion[l]->ext.width, c->motion[l]->ext.height, 1}};
        vk.vkCmdCopyImage(cb, c->motion[l]->img, VK_IMAGE_LAYOUT_GENERAL, c->motion_prev[l]->img, VK_IMAGE_LAYOUT_GENERAL, 1, &cp);
    }
    if (vka_fg_step_on) vka_fg_step(cb, FG_STEP_COPIES);   // DUO
    barrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
}

// Generation gen of ngen between frames count - 1 and count, into outs[gen]:
// the warp at time (gen + 1) / (ngen + 1) (gen 0 is the earliest, shown first),
// still blocks unwarped. The motion and still mask are this pair's, written by
// fg_chain_shared just before this in the same command buffer
void fg_chain_generate(fg_chain *c, VkCommandBuffer cb, uint64_t count, size_t ngen, size_t gen) {
    unsigned slot = (unsigned)(count % FG_SLOTS);
    cbar(cb);   // shared's motion and still writes before the warp reads them
    // sad_lo/sad_hi: the warp's confidence fade on the search's mean SAD per
    // texel (fg_generate.comp), a first cut to tune on the phone; the still
    // threshold above (0.02) is the scale -- a block that barely changed.
    // DUO: DM_FG_GHOST (live, default 0): the newer anti-ghosting generate
    // (fg_generate.comp), from Emu-Native's 2b399a5c4 by Kenny-PR
    fpush_generate pc = {(int32_t)c->ext.width, (int32_t)c->ext.height,
                         (int32_t)c->motion[0]->ext.width, (int32_t)c->motion[0]->ext.height,
                         (float)(gen + 1) / (float)(ngen + 1), 0.03f, 0.10f,
                         VKA_ENV("DM_FG_GHOST", 0) ? 1.0f : 0.0f};
    vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, c->gen_pass.pipe);
    vk.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, c->gen_pass.pl, 0, 1, &c->gen_sets[slot][gen], 0, NULL);
    vk.vkCmdPushConstants(cb, c->gen_pass.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
    vk.vkCmdDispatch(cb, groups(c->ext.width, 3), groups(c->ext.height, 3), 1);
    if (vka_fg_step_on) vka_fg_step(cb, FG_STEP_GENERATE);   // DUO
}
#endif
