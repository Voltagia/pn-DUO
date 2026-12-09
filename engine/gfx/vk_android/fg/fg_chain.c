// SPDX-FileCopyrightText: Copyright 2026 Emu Native
// SPDX-License-Identifier: GPL-3.0-or-later

// The own frame generation chain: our own motion-search frame generation, written
// from scratch (same idea as Lemon FG: a luma pyramid, a block motion search and a
// warp), with no Lossless Scaling code and no DLL. Stage 1 builds the luma pyramid
// only: per game frame, the luminance at 1/4, 1/8 and 1/16 of the frame (fg_luma.comp),
// so its cost can be measured before the motion search of stage 2. The interface
// mirrors lsfg_chain (lsfg/lsfg.h): vka_framegen.c drives either chain.
#if defined(__ANDROID__)
#include "../vka.h"
#include "fg_chain.h"
#include "fg_luma_spv.h"
#include <stdlib.h>
#include <string.h>

#define FG_FORMAT VK_FORMAT_R8G8B8A8_UNORM
#define FG_LUMA_FORMAT VK_FORMAT_R8_UNORM
enum { FG_SLOTS = 2, FG_SETS = FG_LEVELS * FG_SLOTS };

typedef struct { VkImage img; VkDeviceMemory mem; VkImageView view; VkExtent2D ext; VkFormat fmt; } fimg;
typedef struct { VkDescriptorSetLayout dsl; VkPipelineLayout pl; VkPipeline pipe; } fpass;

struct fg_chain {
    int bad;
    VkDescriptorPool pool; VkCommandPool cpool;
    VkSampler samp;
    fpass luma_pass;
    VkDescriptorSet luma_sets[FG_LEVELS][FG_SLOTS];
    fimg *frames[FG_SLOTS];
    fimg *luma[FG_SLOTS][FG_LEVELS];
    fimg imgs[FG_SLOTS * (1 + FG_LEVELS)];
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

// ---------- Resources ----------
static fimg *img_new(fg_chain *c, VkExtent2D ext, VkFormat fmt) {
    if (c->bad) return NULL;
    if (c->nimg >= FG_SLOTS * (1 + FG_LEVELS)) { VRED("fg: more than %d images", FG_SLOTS * (1 + FG_LEVELS)); c->bad = 1; return NULL; }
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

// The luma pass: one compute pipeline from the embedded SPIR-V, one combined
// sampler and one storage image, 20 bytes of push constants (src/dst size, mode)
typedef struct { int32_t src_w, src_h, dst_w, dst_h, mode; } fpush;
_Static_assert(sizeof(fpush) == 20, "luma push constants");
static void pass_new(fg_chain *c, fpass *p) {
    if (c->bad) return;
    VkDescriptorSetLayoutBinding bs[2] = {
        {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
    VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 2, .pBindings = bs};
    VkResult r = vk.vkCreateDescriptorSetLayout(V.dev, &dl, NULL, &p->dsl);
    VkPushConstantRange pc = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(fpush)};
    VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &p->dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc};
    if (!r) r = vk.vkCreatePipelineLayout(V.dev, &li, NULL, &p->pl);
    VkShaderModule sm = VK_NULL_HANDLE;
    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_fg_luma_comp, .pCode = vka_fg_luma_comp};
    if (!r) r = vk.vkCreateShaderModule(V.dev, &mi, NULL, &sm);
    VkComputePipelineCreateInfo pi = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = sm, .pName = "main"}, .layout = p->pl};
    if (!r) r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &pi, NULL, &p->pipe);
    if (sm) vk.vkDestroyShaderModule(V.dev, sm, NULL);
    if (r) { VRED("fg: luma pipeline: %d", r); c->bad = 1; }
}

static VkDescriptorSet set_new(fg_chain *c, const fpass *p) {
    if (c->bad) return VK_NULL_HANDLE;
    VkDescriptorSet s = VK_NULL_HANDLE;
    VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = c->pool, .descriptorSetCount = 1, .pSetLayouts = &p->dsl};
    VkResult r = vk.vkAllocateDescriptorSets(V.dev, &ai, &s);
    if (r) { VRED("fg: descriptor set: %d", r); c->bad = 1; }
    return s;
}

static void set_write(fg_chain *c, VkDescriptorSet s, VkSampler samp, VkImageView src, VkImageView dst) {
    if (c->bad || !s) return;
    VkDescriptorImageInfo ii[2] = {{samp, src, VK_IMAGE_LAYOUT_GENERAL}, {VK_NULL_HANDLE, dst, VK_IMAGE_LAYOUT_GENERAL}};
    VkWriteDescriptorSet w[2] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = s, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii[0]},
                                 {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = s, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &ii[1]}};
    vk.vkUpdateDescriptorSets(V.dev, 2, w, 0, NULL);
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
fg_chain *fg_chain_new(VkExtent2D ext) {
    if (!fk_load()) return NULL;
    fg_chain *c = calloc(1, sizeof *c);
    if (!c) return NULL;
    c->ext = ext;

    // Descriptor pool and sampler
    VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, FG_SETS}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, FG_SETS}};
    VkDescriptorPoolCreateInfo pi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = FG_SETS, .poolSizeCount = 2, .pPoolSizes = ps};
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

    // Luma pass and one descriptor set per (level, slot)
    pass_new(c, &c->luma_pass);
    for (int s = 0; s < FG_SLOTS && !c->bad; s++) {
        for (int l = 0; l < FG_LEVELS; l++) {
            c->luma_sets[l][s] = set_new(c, &c->luma_pass);
            fimg *src = l == 0 ? c->frames[s] : c->luma[s][l - 1];
            set_write(c, c->luma_sets[l][s], c->samp, src ? src->view : VK_NULL_HANDLE, c->luma[s][l] ? c->luma[s][l]->view : VK_NULL_HANDLE);
        }
    }

    // Every image in GENERAL layout, once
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
            r = vk.vkEndCommandBuffer(cb);
        }
        VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb};
        if (!r) { pthread_mutex_lock(&V.qmu); r = vk.vkQueueSubmit(V.q, 1, &si, VK_NULL_HANDLE); pthread_mutex_unlock(&V.qmu); if (!r && !vka_queue_idle()) r = VK_TIMEOUT; }   // (vka_queue_idle: a CPU wait, so a gate holding the queue opens)
        if (r) { VRED("fg: layout setup: %d", r); c->bad = 1; }
    }
    if (c->bad) { fg_chain_free(c); return NULL; }
    VLOG("fg: own chain %ux%u: luma %ux%u, %ux%u, %ux%u", ext.width, ext.height,
         c->luma[0][0]->ext.width, c->luma[0][0]->ext.height, c->luma[0][1]->ext.width, c->luma[0][1]->ext.height,
         c->luma[0][2]->ext.width, c->luma[0][2]->ext.height);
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
    if (c->pool) fk.vkDestroyDescriptorPool(V.dev, c->pool, NULL);
    if (c->cpool) fk.vkDestroyCommandPool(V.dev, c->cpool, NULL);
    if (c->samp) vk.vkDestroySampler(V.dev, c->samp, NULL);
    free(c);
}

VkImage fg_chain_input(fg_chain *c, uint64_t count) { return c->frames[count % FG_SLOTS]->img; }
int fg_chain_debug_images(fg_chain *c, fg_dbg_img *out, int max) {
    const fimg *l[8] = {c->frames[0], c->frames[1], c->luma[0][0], c->luma[0][1], c->luma[0][2], c->luma[1][0], c->luma[1][1], c->luma[1][2]};
    static const char *nm[8] = {"in0", "in1", "luma0_0", "luma0_1", "luma0_2", "luma1_0", "luma1_1", "luma1_2"};
    int n = 0;
    for (int i = 0; i < 8 && n < max; i++) if (l[i]) out[n++] = (fg_dbg_img){l[i]->img, l[i]->ext, l[i]->fmt, nm[i]};
    return n;
}

// The luma pyramid of frame count: level 0 from the input frame, the rest from
// the level below, into this slot's images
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
}

// Stage 1: no generation yet
void fg_chain_generate(fg_chain *c, VkCommandBuffer cb, uint64_t count, size_t ngen, size_t gen) {
    (void)c; (void)cb; (void)count; (void)ngen; (void)gen;
}
#endif
