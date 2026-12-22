// Frame generation in the present (Lossless Scaling's LSFG, ported from Eden in engine/gfx/vk_android/lsfg, GPL-3.0-or-later): the present thread hands each game frame here
// before it presents it (vka_fg_frame, one call in vka_present.c present_main). The frame's picture (the window texture's crop) is copied into the chain's input, the shared
// passes run, and the generated frames between the previous game frame and this one are written to images of their own, which the present shows before the game frame,
// each held for an equal share of the game's measured frame interval (display timing). The work is one command buffer per game frame on the replay's queue: it waits for the
// frame's own timeline value as the present does, and the presents after it read the outputs in queue order behind a full barrier. Off by default; the user's own
// Lossless.dll (the launcher finds it and passes DM_LSFG_DLL) is read once. Without NX_LSFG (a build without the GPL folder) every call reports "not in this build".
// Settings: DM_LSFG=1, DM_LSFG_MULT=2..4, DM_LSFG_TARGET=0|fps, DM_LSFG_FLOW=0 (auto: the optical flow at the game's own resolution) or 25..100 (%), changed while running by
// nxhost_framegen_set (the launcher's in-game settings). What makes the generated frames is a backend (vka_fg_backend.h, picked once by DM_FG_BACKEND); the rest is shared
// DUO: EmuFlow (engine/gfx/vk_android/fg, Emu-Native's own shaders by Kenny-PR, no DLL) is a third backend (DM_FG_BACKEND=emuflow): the luma pyramid, the motion search,
// the still mask and the warp. Shared by every backend here: no generation while the picture is still (DM_FG_STILL), the GPU time of frame generation in the log, and
// EmuFlow's own steps timed (DM_FG_STEPS)
#include "vka.h"
#include "vk_android.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <math.h>
#ifdef NX_LSFG
#include "lsfg/lsfg.h"
#include "vka_fg_pace.h"   // closed-loop pacing math
#include "vka_fg_backend.h"   // what makes the generated frames: LSFG here
#include "fg/fg_chain.h"   // DUO: EmuFlow
#endif

static _Atomic int g_on = -1, g_mult = 2, g_target, g_flow = 75, g_state;   // g_state: 0 off, 1 generating, 2 on and not generating, -1 unavailable
static char g_reason[256] = "off";
static pthread_mutex_t g_rmu = PTHREAD_MUTEX_INITIALIZER;
static void reason(const char *fmt, const char *a) { pthread_mutex_lock(&g_rmu); snprintf(g_reason, sizeof g_reason, fmt, a); pthread_mutex_unlock(&g_rmu); }

static void settings_init(void) {
    int exp = -1;
    if (atomic_load(&g_on) != -1) return;
    const char *e;
    if ((e = getenv("DM_LSFG_MULT"))) atomic_store(&g_mult, atoi(e));
    if ((e = getenv("DM_LSFG_TARGET"))) atomic_store(&g_target, atoi(e));
    if ((e = getenv("DM_LSFG_FLOW"))) atomic_store(&g_flow, atoi(e));
    e = getenv("DM_LSFG");
    atomic_compare_exchange_strong(&g_on, &exp, e && atoi(e) ? 1 : 0);
}

// let window display policy observe initialized requested FG state independently of rendering warm-up.
int nxhost_framegen_enabled(void) { settings_init(); return atomic_load(&g_on) > 0; }

void nxhost_framegen_set(int on, int multiplier, int target_rate, int flow_pct) {
    atomic_store(&g_mult, multiplier < 2 ? 2 : multiplier > 4 ? 4 : multiplier);
    atomic_store(&g_target, target_rate < 0 ? 0 : target_rate);
    atomic_store(&g_flow, flow_pct <= 0 ? 0 : flow_pct < 25 ? 25 : flow_pct > 100 ? 100 : flow_pct);
    atomic_store(&g_on, on ? 1 : 0);
    VLOG("frame generation: %s, x%d, target %d fps, flow %d%%", on ? "on" : "off", atomic_load(&g_mult), atomic_load(&g_target), atomic_load(&g_flow));
}

int nxhost_framegen_status(char *buf, int n) {
    settings_init();
    int st = atomic_load(&g_state);
    if (buf && n > 0) { pthread_mutex_lock(&g_rmu); snprintf(buf, (size_t)n, "%s", g_reason); pthread_mutex_unlock(&g_rmu); }
    return st;
}

#ifndef NX_LSFG
int vka_fg_frame(uint64_t serial, const int *crop, double period, uint64_t fence, int format,
                 double acq_s, double game_wait_s, vka_img **gen, double *hold, double *out_period, uint64_t *wait_ns) {
    (void)serial; (void)crop; (void)period; (void)fence; (void)format; (void)acq_s; (void)game_wait_s; (void)gen;
    settings_init(); *hold = 0; *out_period = 0; *wait_ns = 0;
    if (atomic_load(&g_on) > 0) { atomic_store(&g_state, -1); reason("%s", "not in this build (built without NX_LSFG)"); vka_fps_fg(-1, 1); }
    return 0;
}
const char *nxhost_framegen_backend(void) { return ""; }
void nxhost_framegen_backend_set(const char *name) { (void)name; }
#else
enum { NFG = 3 };
static struct {
    int state;                         // 0 not tried, 1 ready (a backend loaded: be), -1 unavailable
    int ask;                           // the ask be was picked with (VKA_FG_ASK_*), valid while state is not 0: a different one chosen in game picks again
    const vka_fg_backend *be; int built; VkExtent2D ext; int flow;   // built: be is made for ext (and flow, when it uses one)
    vka_img *out[LSFG_MAX_GENERATIONS]; VkImageView out_view[LSFG_MAX_GENERATIONS];
    VkCommandPool pool; struct { VkCommandBuffer cb; VkFence fence; vka_img *held; int submitted; } fr[NFG]; unsigned fi;
    lsfg_pacer pacer; uint64_t count; uint32_t warm_streak; size_t prev_ng;   // prev_ng
    double out_period, longer_since;   // the output period the window's frame rate is set for, and since when a longer one is wanted
} F;

// The generator: the one running ("lsfg", "zerofg"; "" before one loaded or when none could), for the launcher's overlay. A choice made in game
// (nxhost_framegen_backend_set: "lsfg", "zerofg" or "auto") drops the running one at the next game frame and picks again, as DM_FG_BACKEND does at the start
static _Atomic int g_backend = -1, g_live_ask = -1;
const char *nxhost_framegen_backend(void) { int b = atomic_load(&g_backend); return b < 0 ? "" : vka_fg_backend_name(b); }
void nxhost_framegen_backend_set(const char *name) {
    int ask = vka_fg_backend_ask(name);
    if (ask == VKA_FG_ASK_UNKNOWN) { VRED("frame generation: generator %s chosen in game is not lsfg, zerofg, emuflow or auto: ignored", name ? name : "(null)"); return; }
    atomic_store(&g_live_ask, ask);
}

static double mono_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

// DUO: frame generation's own GPU time, every backend, which the game's "GPU busy" (vka_exec.c) does not count: a timestamp after the full barrier that opens its
// command buffer and one after the barrier that closes it, read once the slot's fence is done; "[vk] frame generation GPU" every 5 s. It covers the copy of the
// game frame in, the shared work (lumas and motion, or LSFG's) and every generated frame.
static struct { VkQueryPool qp; int ok; double ns; PFN_vkCmdResetQueryPool reset; PFN_vkCmdWriteTimestamp write; PFN_vkGetQueryPoolResults get;
                int on[NFG], ng[NFG], st[NFG]; const char *be; double sum, max, t0; unsigned n, ngen, nst; } FT = {.ok = -1};
static int ft_init(void) {
    if (FT.ok >= 0) return FT.ok;
    FT.ok = 0;
    PFN_vkCreateQueryPool create = (PFN_vkCreateQueryPool)vk.vkGetDeviceProcAddr(V.dev, "vkCreateQueryPool");
    FT.reset = (PFN_vkCmdResetQueryPool)vk.vkGetDeviceProcAddr(V.dev, "vkCmdResetQueryPool");
    FT.write = (PFN_vkCmdWriteTimestamp)vk.vkGetDeviceProcAddr(V.dev, "vkCmdWriteTimestamp");
    FT.get = (PFN_vkGetQueryPoolResults)vk.vkGetDeviceProcAddr(V.dev, "vkGetQueryPoolResults");
    VkQueryPoolCreateInfo ci = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = 2 * NFG};
    if (!create || !FT.reset || !FT.write || !FT.get || V.props.limits.timestampPeriod <= 0 || create(V.dev, &ci, NULL, &FT.qp)) { VLOG("frame generation GPU time: no timestamps"); return 0; }
    FT.ns = V.props.limits.timestampPeriod; FT.ok = 1;
    return 1;
}
static void ft_read(unsigned k, const char *be) {   // slot k's fence is done: its two timestamps are there
    if (k >= NFG || !FT.on[k]) return;
    FT.on[k] = 0;
    if (be != FT.be) { FT.be = be; FT.sum = FT.max = 0; FT.n = FT.ngen = FT.nst = 0; FT.t0 = 0; }   // the backend changed: a new window
    uint64_t t[2];
    if (FT.get(V.dev, FT.qp, 2 * k, 2, sizeof t, t, sizeof t[0], VK_QUERY_RESULT_64_BIT) || t[1] < t[0]) return;
    double ms = (double)(t[1] - t[0]) * FT.ns / 1e6, now = mono_s();
    FT.sum += ms; FT.n++; FT.ngen += (unsigned)FT.ng[k]; FT.nst += (unsigned)FT.st[k]; if (ms > FT.max) FT.max = ms;
    if (!FT.t0) FT.t0 = now;
    if (now - FT.t0 >= 5.0) {
        VLOG("frame generation GPU (%s): %.2f ms a game frame on average, at most %.2f ms, over %u game frames and %u generated frames; %u game frames still (no generation)",
             be, FT.sum / FT.n, FT.max, FT.n, FT.ngen, FT.nst);
        FT.sum = FT.max = 0; FT.n = FT.ngen = FT.nst = 0; FT.t0 = now;
    }
}

// DUO: DM_FG_STEPS=<n> (live, default 10; 0 = off): EmuFlow's GPU time step by step, on one generating game frame in n: a timestamp after the input copy, the still check's
// thumbnail, the lumas, the motion search, the still mask, the motion copies and the generated frames (fg_chain.c marks its own), averaged over 5 s into one
// "[vk] frame generation steps" line. The idea is Emu-Native's per-pass timing (Kenny-PR, f381f73e0), here on this file's own queries and without DM_VK_GPUPROF, which
// times the whole game frame and stalls it. The other frames record no mark. vka_present.c times the picture's scaling under the same switch
enum { FS_MARKS = 1 + FG_STEP_N + LSFG_MAX_GENERATIONS };
static struct { VkQueryPool qp; int ok, slot, n[NFG], step[NFG][FS_MARKS]; double sum[FG_STEP_N], t0; unsigned frames, seen; } FS = {.ok = -1};
int vka_fg_step_on;
static int fs_init(void) {
    if (FS.ok >= 0) return FS.ok;
    FS.ok = 0;
    PFN_vkCreateQueryPool create = (PFN_vkCreateQueryPool)vk.vkGetDeviceProcAddr(V.dev, "vkCreateQueryPool");
    VkQueryPoolCreateInfo ci = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = NFG * FS_MARKS};
    if (!ft_init() || !create || create(V.dev, &ci, NULL, &FS.qp)) { VLOG("frame generation steps: no timestamps"); return 0; }
    FS.ok = 1;
    return 1;
}
void vka_fg_step(VkCommandBuffer cb, int step) {   // step ended (-1: the first mark, where the input copy starts)
    int k = FS.slot;
    if (!vka_fg_step_on || FS.n[k] >= FS_MARKS) return;
    FS.step[k][FS.n[k]] = step;
    FT.write(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, FS.qp, (uint32_t)(k * FS_MARKS + FS.n[k]++));
}
static void fs_begin(VkCommandBuffer cb, unsigned k, int generating) {
    int every = VKA_ENV("DM_FG_STEPS", 10);
    vka_fg_step_on = 0;
    if (k >= NFG || !generating || every <= 0 || FS.seen++ % (unsigned)every || !fs_init()) return;
    FS.slot = (int)k; FS.n[k] = 0; vka_fg_step_on = 1;
    FT.reset(cb, FS.qp, k * FS_MARKS, FS_MARKS);
    vka_fg_step(cb, -1);
}
static void fs_read(unsigned k) {   // slot k's fence is done
    if (k >= NFG || !FS.n[k]) return;
    uint64_t t[FS_MARKS]; int n = FS.n[k];
    FS.n[k] = 0;
    if (FT.get(V.dev, FS.qp, k * FS_MARKS, (uint32_t)n, sizeof t, t, sizeof t[0], VK_QUERY_RESULT_64_BIT)) return;
    for (int i = 1; i < n; i++) if (t[i] > t[i - 1]) FS.sum[FS.step[k][i]] += (double)(t[i] - t[i - 1]) * FT.ns / 1e6;
    FS.frames++;
    double now = mono_s();
    if (!FS.t0) FS.t0 = now;
    if (now - FS.t0 < 5.0) return;
    const double *s = FS.sum, f = FS.frames;
    VLOG("frame generation steps (EmuFlow): input copy %.2f, still check %.2f, luma %.2f, motion search %.2f, still mask %.2f, motion copies %.2f, generate %.2f ms a game frame, over %u timed frames",
         s[FG_STEP_INPUT] / f, s[FG_STEP_THUMB] / f, s[FG_STEP_LUMA] / f, s[FG_STEP_SEARCH] / f, s[FG_STEP_STILL] / f, s[FG_STEP_COPIES] / f, s[FG_STEP_GENERATE] / f, FS.frames);
    memset(FS.sum, 0, sizeof FS.sum); FS.frames = 0; FS.t0 = now;
}

// DUO: DM_FG_STILL (live, default 1): no frame generation while the picture is still. Each game frame the GPU blits the window texture to a 160x90 thumbnail and copies
// it to host memory (57.6 KB); the CPU compares it with the previous one once that submission is done (no wait: the slot's fence, checked without blocking). After
// STILL_RUN game frames in a row with at most STILL_MAX of the 14,400 thumbnail pixels changed by more than STILL_DIFF in a channel, the chain's work (shared and
// generated frames) is skipped and the game frame is shown for its whole period, so a still menu or dialogue costs neither the chain's GPU time nor the generated
// presents. The first changed reading ends it; the next game frame runs the shared work without generating (the chain's own history catches up) and generation
// goes on after it. The reading lags a game frame or so: the first one or two game frames of new motion are shown without a generated frame in between. A change
// in a small part of the picture (a cursor) that the thumbnail misses is still shown on every game frame, only without a generated frame in between
enum { ST_W = 160, ST_H = 90, STILL_RUN = 3, STILL_DIFF = 4, STILL_MAX = 72 };
static struct { int ok, inited; VkImage img; VkDeviceMemory imem, bmem; VkBuffer buf; uint8_t *map; uint8_t last[ST_W * ST_H * 4]; int have_last;
                int pend[NFG]; uint64_t seq[NFG], next, sub; int run, changed, skipping, resume; unsigned stills, entered; } S = {.ok = -1};
static int st_init(void) {
    if (S.ok >= 0) return S.ok;
    S.ok = 0;
    VkFormatProperties fp; vk.vkGetPhysicalDeviceFormatProperties(V.pd, VK_FORMAT_R8G8B8A8_UNORM, &fp);
    if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT) || !(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_TRANSFER_SRC_BIT)) { VLOG("frame generation still check: no RGBA8 blit target"); return 0; }
    VkImageCreateInfo ii = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = {ST_W, ST_H, 1}, .mipLevels = 1, .arrayLayers = 1,
                            .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
    if (vk.vkCreateImage(V.dev, &ii, NULL, &S.img)) { VLOG("frame generation still check: no thumbnail image"); return 0; }
    VkMemoryRequirements mr; vk.vkGetImageMemoryRequirements(V.dev, S.img, &mr);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0)};
    if (ai.memoryTypeIndex == UINT32_MAX || vk.vkAllocateMemory(V.dev, &ai, NULL, &S.imem) || vk.vkBindImageMemory(V.dev, S.img, S.imem, 0)) { VLOG("frame generation still check: no thumbnail memory"); return 0; }
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = (VkDeviceSize)NFG * ST_W * ST_H * 4, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT, .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    if (vk.vkCreateBuffer(V.dev, &bi, NULL, &S.buf)) { VLOG("frame generation still check: no readback buffer"); return 0; }
    vk.vkGetBufferMemoryRequirements(V.dev, S.buf, &mr);
    const VkMemoryPropertyFlags hv = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    uint32_t t = vka_mem_type(mr.memoryTypeBits, hv | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, 0);   // cached: the CPU reads it
    if (t == UINT32_MAX) t = vka_mem_type(mr.memoryTypeBits, hv, 0);
    VkMemoryAllocateInfo ba = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = t};
    void *m = NULL;
    if (t == UINT32_MAX || vk.vkAllocateMemory(V.dev, &ba, NULL, &S.bmem) || vk.vkBindBufferMemory(V.dev, S.buf, S.bmem, 0) || vk.vkMapMemory(V.dev, S.bmem, 0, VK_WHOLE_SIZE, 0, &m) || !m) {
        VLOG("frame generation still check: no host memory for the readback"); return 0; }
    S.map = m; S.ok = 1;
    VLOG("frame generation still check: on (DM_FG_STILL=0 off): a %dx%d thumbnail a game frame, no generation after %d unchanged game frames", ST_W, ST_H, STILL_RUN);
    return 1;
}
static void st_reset(void) { S.run = S.changed = S.skipping = S.resume = 0; S.have_last = 0; for (int i = 0; i < NFG; i++) S.pend[i] = 0; S.next = S.sub; }
static void st_poll(void) {   // the readings of finished submissions, in submission order, without waiting
    for (;;) {
        int j = -1; for (int i = 0; i < NFG; i++) if (S.pend[i] && S.seq[i] == S.next) j = i;
        if (j < 0 || vk.vkGetFenceStatus(V.dev, F.fr[j].fence) != VK_SUCCESS) return;
        S.pend[j] = 0; S.next++;
        const uint8_t *px = S.map + (size_t)j * ST_W * ST_H * 4;
        if (S.have_last) {
            int n = 0;
            for (int i = 0; i < ST_W * ST_H && n <= STILL_MAX; i++) {
                const uint8_t *a = px + 4 * i, *b = S.last + 4 * i;
                if (abs(a[0] - b[0]) > STILL_DIFF || abs(a[1] - b[1]) > STILL_DIFF || abs(a[2] - b[2]) > STILL_DIFF) n++;
            }
            if (n <= STILL_MAX) S.run++; else { S.run = 0; S.changed = 1; }
        }
        memcpy(S.last, px, sizeof S.last); S.have_last = 1;
    }
}
static void unavailable(const char *why, const char *a) { F.state = -1; atomic_store(&g_backend, -1); reason(why, a); atomic_store(&g_state, -1); VRED("frame generation unavailable: %s", g_reason); }

// The device must have what the shaders use (Float16, StorageImageExtendedFormats, StorageImageWriteWithoutFormat), null descriptors, and storage images of the chain's formats
static const char *device_miss(void) {
    VkPhysicalDeviceVulkan12Features f12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceFeatures2 f2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &f12};
    vk.vkGetPhysicalDeviceFeatures2(V.pd, &f2);
    const char *miss = !f12.shaderFloat16 ? "shaderFloat16" : !f2.features.shaderStorageImageExtendedFormats ? "shaderStorageImageExtendedFormats"
                     : !f2.features.shaderStorageImageWriteWithoutFormat ? "shaderStorageImageWriteWithoutFormat" : !V.null_desc ? "null descriptors (robustness2)" : NULL;
    VkFormat fmts[3] = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8_UNORM, VK_FORMAT_R16G16B16A16_SFLOAT};
    for (int i = 0; i < 3 && !miss; i++) {
        VkFormatProperties fp; vk.vkGetPhysicalDeviceFormatProperties(V.pd, fmts[i], &fp);
        if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) || !(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)) miss = "storage images of R8, RGBA8 or RGBA16F";
    }
    return miss;
}

// ---------- LSFG, the backend that reads the player's Lossless.dll ----------
static struct { lsfg_modules mods; lsfg_chain *chain; int loaded; } L;
static int lsfg_load(char *why, int n) {
    const char *miss = device_miss();
    if (miss) { snprintf(why, (size_t)n, "the GPU lacks %s", miss); return 0; }
    if (L.loaded) return 1;   // picked again in the same run (a switch back from ZeroFG in game): the DLL's modules are still here
    const char *path = getenv("DM_LSFG_DLL");
    if (!path || !*path) { snprintf(why, (size_t)n, "%s", "no Lossless.dll (the launcher looks in Documents/Emulation/bios, Switch2 and the app's files; or pick it in the launcher)"); return 0; }
    uint64_t t0 = now_ns();
    int r = lsfg_dll_load(path, &L.mods);
    if (r) { snprintf(why, (size_t)n, "%s: %s", path, lsfg_status_name(r)); return 0; }
    VLOG("frame generation: %d shaders from %s (%.1f ms)", L.mods.n, path, (now_ns() - t0) / 1e6);
    L.loaded = 1;
    return 1;
}
static int lsfg_build(VkExtent2D e, int flow, vka_img *const outs[LSFG_MAX_GENERATIONS], VkImageView views[LSFG_MAX_GENERATIONS]) {
    VkImage imgs[LSFG_MAX_GENERATIONS];
    for (int i = 0; i < LSFG_MAX_GENERATIONS; i++) imgs[i] = outs[i]->img;
    uint64_t t0 = now_ns();
    L.chain = lsfg_chain_new(&L.mods, e, flow ? flow / 100.0f : 1.0f, imgs, views);
    if (!L.chain) return 0;
    VLOG("frame generation: chain for %ux%u made in %.1f ms", e.width, e.height, (now_ns() - t0) / 1e6);
    return 1;
}
static VkImage lsfg_input(uint64_t count) { return lsfg_chain_input(L.chain, count); }
static size_t lsfg_record(VkCommandBuffer cb, unsigned slot, uint64_t count, int warm, size_t ng) {
    (void)slot;
    if (warm) lsfg_chain_shared(L.chain, cb, count);
    for (size_t g = 0; g < ng; g++) lsfg_chain_generate(L.chain, cb, count, ng, g);
    return ng;
}
static void lsfg_free(void) { lsfg_chain_free(L.chain); L.chain = NULL; }
static int lsfg_debug(lsfg_dbg_img *out, int max) { return lsfg_chain_debug_images(L.chain, out, max); }
static const vka_fg_backend LSFG = {"lsfg", NFG, 1, lsfg_load, lsfg_build, NULL, lsfg_input, lsfg_record, lsfg_free, lsfg_debug};

// ---------- DUO: EmuFlow, the backend of Emu-Native's own shaders (fg/fg_chain.c, Kenny-PR; GPL-3.0-or-later as lsfg/), no DLL ----------
// Its shared work (the luma pyramid, the motion search and the still mask) runs every game frame, warm or not: the chain's history is its own. Less ghosting is its
// own switch (DM_FG_GHOST, read live by fg_chain.c); its steps are timed under DM_FG_STEPS (fs_begin below)
static struct { fg_chain *chain; } EF;
static int emuflow_load(char *why, int n) {
    const char *miss = device_miss();
    if (miss) { snprintf(why, (size_t)n, "the GPU lacks %s", miss); return 0; }
    return 1;
}
static int emuflow_build(VkExtent2D e, int flow, vka_img *const outs[LSFG_MAX_GENERATIONS], VkImageView views[LSFG_MAX_GENERATIONS]) {
    (void)flow;
    _Static_assert(FG_MAX_GENERATIONS == LSFG_MAX_GENERATIONS, "EmuFlow writes the shared outputs");
    VkImage imgs[LSFG_MAX_GENERATIONS];
    for (int i = 0; i < LSFG_MAX_GENERATIONS; i++) imgs[i] = outs[i]->img;
    uint64_t t0 = now_ns();
    EF.chain = fg_chain_new(e, imgs, views);
    if (!EF.chain) return 0;
    VLOG("frame generation: EmuFlow for %ux%u made in %.1f ms", e.width, e.height, (now_ns() - t0) / 1e6);
    return 1;
}
static VkImage emuflow_input(uint64_t count) { return fg_chain_input(EF.chain, count); }
static size_t emuflow_record(VkCommandBuffer cb, unsigned slot, uint64_t count, int warm, size_t ng) {
    (void)slot; (void)warm;
    fg_chain_shared(EF.chain, cb, count);
    for (size_t g = 0; g < ng; g++) fg_chain_generate(EF.chain, cb, count, ng, g);
    return ng;
}
static void emuflow_free(void) { fg_chain_free(EF.chain); EF.chain = NULL; }
static int emuflow_debug(lsfg_dbg_img *out, int max) {   // fg_dbg_img has the same fields: inputs, luma, motion, still
    fg_dbg_img im[16]; int n = fg_chain_debug_images(EF.chain, im, max < 16 ? max : 16);
    for (int i = 0; i < n; i++) out[i] = (lsfg_dbg_img){im[i].img, im[i].ext, im[i].fmt, im[i].name};
    return n;
}
static const vka_fg_backend EMUFLOW = {"emuflow", NFG, 0, emuflow_load, emuflow_build, NULL, emuflow_input, emuflow_record, emuflow_free, emuflow_debug};

// The backend, picked once when frame generation first runs (DM_FG_BACKEND, vka_fg_backend.h); one log line says which and why
#ifdef NX_ZEROFG
extern const vka_fg_backend vka_fg_zerofg;   // vka_fg_zerofg.c
#endif
static const vka_fg_backend *const BACKENDS[VKA_FG_NBACKENDS] = {[VKA_FG_LSFG] = &LSFG,
#ifdef NX_ZEROFG
    [VKA_FG_ZEROFG] = &vka_fg_zerofg,
#endif
    [VKA_FG_EMUFLOW] = &EMUFLOW,
};
static int load(void) {
    if (F.state) return F.state > 0;
    const char *e = getenv("DM_FG_BACKEND");
    { const char *own = getenv("DM_FG_OWN"); if ((!e || !*e) && own && atoi(own)) e = "emuflow"; }   // DUO: DM_FG_OWN=1, EmuFlow's switch before the backends
    int live = atomic_load(&g_live_ask), ask = vka_fg_backend_ask(e), built[VKA_FG_NBACKENDS], order[VKA_FG_NBACKENDS];
    if (live >= 0) { ask = live; e = vka_fg_ask_name(live); }   // chosen in game since the start
    F.ask = ask;
    for (int b = 0; b < VKA_FG_NBACKENDS; b++) built[b] = BACKENDS[b] != NULL;
    if (ask == VKA_FG_ASK_UNKNOWN) VRED("frame generation: DM_FG_BACKEND=%s is not lsfg, zerofg, emuflow or auto: auto", e);
    int n = vka_fg_backend_order(ask, built, order);
    if (!n) { unavailable("DM_FG_BACKEND=%s: not in this build", e); return 0; }
    char why[VKA_FG_NBACKENDS][200];
    for (int i = 0; i < n; i++) {
        const vka_fg_backend *b = BACKENDS[order[i]];
        why[i][0] = 0;
        if (!b->load(why[i], (int)sizeof why[i])) continue;
        if (ask == VKA_FG_ASK_LSFG || ask == VKA_FG_ASK_ZEROFG || ask == VKA_FG_ASK_EMUFLOW) VLOG("frame generation: %s (DM_FG_BACKEND=%s)", b->name, e);
        else if (!i) VLOG("frame generation: %s (auto: %s)", b->name, order[i] == VKA_FG_LSFG ? "Lossless.dll loaded" : "LSFG is not in this build");
        else VLOG("frame generation: %s (auto: %s not available: %s)", b->name, BACKENDS[order[0]]->name, why[0]);
        F.be = b; F.state = 1; atomic_store(&g_backend, order[i]);
        return 1;
    }
    if (n == 1) { unavailable("%s", why[0]); return 0; }
    char all[420]; snprintf(all, sizeof all, "%s: %s; %s: %s", BACKENDS[order[0]]->name, why[0], BACKENDS[order[1]]->name, why[1]);
    unavailable("%s", all);
    return 0;
}

static void teardown(void) {
    if (!F.built && !F.out[0]) return;
    vka_queue_idle();   // (a CPU wait: a gate holding the queue opens, vka_dev.c)
    for (int i = 0; i < NFG; i++) if (F.fr[i].held) { vka_tex_drop(F.fr[i].held); F.fr[i].held = NULL; }
    if (F.be) F.be->free();
    F.built = 0;
    for (int i = 0; i < LSFG_MAX_GENERATIONS; i++) {
        if (F.out_view[i]) vk.vkDestroyImageView(V.dev, F.out_view[i], NULL);
        F.out_view[i] = VK_NULL_HANDLE;
        if (F.out[i]) vka_tex_drop(F.out[i]);   // the last reference: destroyed by vka_tex.c (with the views the present made of it)
        F.out[i] = NULL;
    }
    lsfg_pacer_reset(&F.pacer); F.count = 0; F.warm_streak = 0; F.prev_ng = 0; F.out_period = 0; F.longer_since = 0;
    st_reset();   // DUO: the still check starts again (the slots' fences are idle now)
}

// An output as a vka_img, so the present shows it as it shows the window texture (blit or the rotated copy) and keeps it alive while it reads it
static vka_img *out_new(VkExtent2D e, int i, VkImageView *view) {
    vka_img *im = calloc(1, sizeof *im);
    if (!im) return NULL;
    im->serial = 0xF6000000ull + (uint64_t)i; im->refs = 1; im->inited = 1; im->gpu_owned = 1;
    im->f = (vka_fmt){VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM, 0, 0, 4, 1, 1};
    im->d.target = NVN_TEXTURE_TARGET_2D; im->d.width = e.width; im->d.height = e.height;
    im->usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    im->aspect = VK_IMAGE_ASPECT_COLOR_BIT; im->w = e.width; im->h = e.height; im->depth = im->layers = im->levels = im->samples = 1;
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = im->f.vk, .extent = {e.width, e.height, 1}, .mipLevels = 1, .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = im->usage};
    VkResult r = vk.vkCreateImage(V.dev, &ci, NULL, &im->img);
    VkMemoryRequirements mr = {0}; if (!r) vk.vkGetImageMemoryRequirements(V.dev, im->img, &mr);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0)};
    if (!r && ai.memoryTypeIndex == UINT32_MAX) r = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    if (!r) r = vk.vkAllocateMemory(V.dev, &ai, NULL, &im->m.dm);   // its own allocation (vka_imem with no block; size 0: not in the image memory stats)
    if (!r) r = vk.vkBindImageMemory(V.dev, im->img, im->m.dm, 0);
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = im->img, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = im->f.vk, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    if (!r) r = vk.vkCreateImageView(V.dev, &vi, NULL, view);
    if (r) { VRED("frame generation: output image %ux%u: %d", e.width, e.height, r); vka_tex_drop(im); return NULL; }
    return im;
}
vka_img *vka_fg_image_new(VkExtent2D e, int i, VkImageView *view) { return out_new(e, i, view); }   // for a backend's own images (vka_fg_backend.h)

static VkFormat raw_unorm_twin(VkFormat f) {   // as vka_present.c's
    switch (f) {
    case VK_FORMAT_R8G8B8A8_SRGB: return VK_FORMAT_R8G8B8A8_UNORM;
    case VK_FORMAT_B8G8R8A8_SRGB: return VK_FORMAT_B8G8R8A8_UNORM;
    case VK_FORMAT_A8B8G8R8_SRGB_PACK32: return VK_FORMAT_A8B8G8R8_UNORM_PACK32;
    default: return f;
    }
}
// The window texture's own format when it shares an image of another format (vka_tex.c same_shape; vka_present.c present_fmt presents it through a view in that format),
// else VK_FORMAT_UNDEFINED. Fire Emblem Fortune's Weave's RGBA8 window textures can lie over its A2B10G10R10 target's image when that image is still alive at their first
// use: a blit reads the image's format, the chain got the RGBA8 bits as 10:10:10:2, and every generated frame was blue/violet noise while the game's own frames were clean.
static VkFormat own_fmt(const vka_img *im, int format) {
    VkFormat own = raw_unorm_twin(im->f.vk); vka_fmt wf;
    if (!format || !vka_fmt_of(format, &wf)) return VK_FORMAT_UNDEFINED;
    VkFormat w = raw_unorm_twin(wf.vk);
    if (w == own || !(vkfl_has(&im->fl, im->f.vk, w) || vkfl_has(&im->fl, im->f.vk, wf.vk))) return VK_FORMAT_UNDEFINED;
    return w;
}

static int rebuild_now(VkExtent2D e, int flow);
// On the present thread, which the game's thread waits for: the gates' time stands still meanwhile (vka_gate_host_stall), or a GPU wait for the game's next signal
// ran out during the chain's 327 ms and banned its event for the rest of the run
static int rebuild(VkExtent2D e, int flow) { vka_gate_host_stall(1); int ok = rebuild_now(e, flow); vka_gate_host_stall(0); return ok; }
static int rebuild_now(VkExtent2D e, int flow) {
    teardown();
    for (int i = 0; i < LSFG_MAX_GENERATIONS; i++) if (!(F.out[i] = out_new(e, i, &F.out_view[i]))) { teardown(); return 0; }
    if (!F.be->build(e, flow, F.out, F.out_view)) { teardown(); return 0; }
    F.built = 1; F.ext = e; F.flow = flow;
    return 1;
}

// DM_LSFG_DUMP=<n> (live; set it again to another value to dump again): the next n game frames that generate write their chain's images and their generated frames as
// PNGs into the DM_CTL folder (lsfg-<count>-<name>.png), after the frame generation's submission is done; the present waits for it (a diagnostic: the frame hitches).
// RGBA8 as it is, R8 as grey, RGBA16F (motion) channel by channel as grey around 128 scaled to the largest magnitude, logged
static float half_f(uint16_t h) {
    uint32_t s = h >> 15, e = h >> 10 & 31, m = h & 1023; float v = e == 0 ? m / 16777216.0f : e == 31 ? 65504.0f : (1.0f + m / 1024.0f) * (float)(1u << e) / 32768.0f;
    return s ? -v : v;
}
static void fg_dump(unsigned k, uint64_t count, size_t ng) {
    lsfg_dbg_img im[16]; int n = F.be->debug_images ? F.be->debug_images(im, 12) : 0;   // (none: the generated frames only)
    for (size_t g = 0; g < ng && n < 16; g++) { static const char *gn[3] = {"gen0", "gen1", "gen2"}; im[n++] = (lsfg_dbg_img){F.out[g]->img, F.ext, VK_FORMAT_R8G8B8A8_UNORM, gn[g]}; }
    VkDeviceSize off[16], tot = 0;
    for (int i = 0; i < n; i++) { int bpp = im[i].fmt == VK_FORMAT_R8_UNORM ? 1 : im[i].fmt == VK_FORMAT_R16G16B16A16_SFLOAT ? 8 : 4; off[i] = tot; tot += ((VkDeviceSize)im[i].ext.width * im[i].ext.height * bpp + 255) & ~(VkDeviceSize)255; }
    vk.vkWaitForFences(V.dev, 1, &F.fr[k].fence, VK_TRUE, 2000000000ull);
    VkBuffer buf = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE; void *map = NULL; VkCommandBuffer cb = VK_NULL_HANDLE; VkFence fe = VK_NULL_HANDLE;
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = tot, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    VkResult r = vk.vkCreateBuffer(V.dev, &bi, NULL, &buf);
    VkMemoryRequirements mr = {0}; if (!r) vk.vkGetBufferMemoryRequirements(V.dev, buf, &mr);
    uint32_t t = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = t};
    if (!r && t == UINT32_MAX) r = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    if (!r) r = vk.vkAllocateMemory(V.dev, &ai, NULL, &mem);
    if (!r) r = vk.vkBindBufferMemory(V.dev, buf, mem, 0);
    if (!r) r = vk.vkMapMemory(V.dev, mem, 0, VK_WHOLE_SIZE, 0, &map);
    static VkCommandBuffer dcb;   // (one for every dump, from the frame generation's pool: the table has no vkFreeCommandBuffers)
    VkCommandBufferAllocateInfo ca = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = F.pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    if (!r && !dcb) r = vk.vkAllocateCommandBuffers(V.dev, &ca, &dcb);
    cb = dcb; if (!r) vk.vkResetCommandBuffer(cb, 0);
    VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if (!r) r = vk.vkCreateFence(V.dev, &fi, NULL, &fe);
    if (!r) {
        VkCommandBufferBeginInfo cbi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        vk.vkBeginCommandBuffer(cb, &cbi); vka_barrier(cb);
        for (int i = 0; i < n; i++) { VkBufferImageCopy c = {off[i], 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {im[i].ext.width, im[i].ext.height, 1}}; vk.vkCmdCopyImageToBuffer(cb, im[i].img, VK_IMAGE_LAYOUT_GENERAL, buf, 1, &c); }
        VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
        vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
        vk.vkEndCommandBuffer(cb);
        VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb};
        pthread_mutex_lock(&V.qmu); r = vk.vkQueueSubmit(V.q, 1, &si, fe); pthread_mutex_unlock(&V.qmu);
        if (!r) r = vk.vkWaitForFences(V.dev, 1, &fe, VK_TRUE, 2000000000ull);
    }
    char line[600]; int o = snprintf(line, sizeof line, "frame generation: dump of game frame %llu (%zu generated, %ux%u, flow %d%%):", (unsigned long long)count, ng, F.ext.width, F.ext.height, F.flow);
    for (int i = 0; !r && i < n; i++) {
        int w = (int)im[i].ext.width, h = (int)im[i].ext.height; uint8_t *rgb = malloc((size_t)w * h * 3); if (!rgb) break;
        const uint8_t *s = (const uint8_t *)map + off[i]; float mx[3] = {0, 0, 0};
        if (im[i].fmt == VK_FORMAT_R16G16B16A16_SFLOAT) {
            const uint16_t *p = (const uint16_t *)s;
            for (size_t q = 0; q < (size_t)w * h; q++) for (int c = 0; c < 3; c++) { float v = fabsf(half_f(p[4 * q + c])); if (v > mx[c] && v < 65504.0f) mx[c] = v; }
            for (size_t q = 0; q < (size_t)w * h; q++) for (int c = 0; c < 3; c++) { float v = mx[c] > 0 ? half_f(p[4 * q + c]) / mx[c] : 0; if (v > 1) v = 1; if (v < -1) v = -1; rgb[3 * q + c] = (uint8_t)(128 + v * 127); }
        } else if (im[i].fmt == VK_FORMAT_R8_UNORM) { for (size_t q = 0; q < (size_t)w * h; q++) rgb[3 * q] = rgb[3 * q + 1] = rgb[3 * q + 2] = s[q]; }
        else { for (size_t q = 0; q < (size_t)w * h; q++) { rgb[3 * q] = s[4 * q]; rgb[3 * q + 1] = s[4 * q + 1]; rgb[3 * q + 2] = s[4 * q + 2]; } }
        char path[1200]; snprintf(path, sizeof path, "%s/lsfg-%llu-%s.png", vka_ctl_dir(), (unsigned long long)count, im[i].name);
        int ok = vka_png_rgb(path, rgb, w, h); free(rgb);
        if (o < (int)sizeof line) o += snprintf(line + o, sizeof line - (size_t)o, " %s %dx%d%s", im[i].name, w, h, ok ? "" : " (not written)");
        if (im[i].fmt == VK_FORMAT_R16G16B16A16_SFLOAT && o < (int)sizeof line) o += snprintf(line + o, sizeof line - (size_t)o, " [max %.3g %.3g %.3g]", mx[0], mx[1], mx[2]);
    }
    if (r) VLOG("frame generation: dump of game frame %llu failed (%d)", (unsigned long long)count, r); else VLOG("%s", line);
    if (fe) vk.vkDestroyFence(V.dev, fe, NULL);
    if (buf) vk.vkDestroyBuffer(V.dev, buf, NULL);
    if (mem) vk.vkFreeMemory(V.dev, mem, NULL);
}

static int fence_step(void *f) { return (int)vk.vkWaitForFences(V.dev, 1, (VkFence *)f, VK_TRUE, 100000000ull); }
int vka_fg_frame(uint64_t serial, const int *crop, double period, uint64_t fence, int format,
                 double acq_s, double game_wait_s, vka_img **gen, double *hold, double *out_period, uint64_t *wait_ns) {
    settings_init();
    *hold = 0; *out_period = 0; *wait_ns = 0;
    if (vka_hung()) return 0;
    int on = atomic_load(&g_on) > 0, mult = atomic_load(&g_mult), target = atomic_load(&g_target), flow = atomic_load(&g_flow);
    int live = atomic_load(&g_live_ask);
    if (F.state && vka_fg_backend_switch(live, F.ask)) {   // another generator chosen in game: drop this one (or its failure) and pick again
        VLOG("frame generation: %s chosen in game (was %s)", vka_fg_ask_name(live), F.be ? F.be->name : "unavailable");
        teardown(); F.state = 0; F.be = NULL; atomic_store(&g_backend, -1);
    }
    if (!on) {
        if (F.built) { teardown(); VLOG("frame generation off"); }
        // Off forgets a failure (LSFG without its DLL, say): the overlay and the panel say off, and the next on tries the choice again
        if (F.state < 0) { F.state = vka_fg_state_when_off(F.state); F.be = NULL; atomic_store(&g_backend, -1); }
        atomic_store(&g_state, 0); reason("%s", "off");
        vka_fps_fg(0, 1);
        return 0;
    }
    if (!load()) { vka_fps_fg(-1, 1); return 0; }
    // The game's frame period is never shorter than the host's frame limit allows (hle_fpslock.c): a game that asks for interval 1 (16.7 ms) but is held to 30 fps has two
    // refreshes of a 60 Hz panel a frame, room for one generated frame, and its output rate is 60, not 120. Donkey Kong Bananza's presents ride the host's tick
    // (DM_PRESENT_INTERVAL=display, 8.3 ms at 120 Hz) whatever its limit
    int nxhost_fps_limit_get(void) __attribute__((weak)), nxhost_fps_decoupled(void) __attribute__((weak));
    { int lim = &nxhost_fps_limit_get ? nxhost_fps_limit_get() : 0; if (lim > 0 && period < 1.0 / lim) period = 1.0 / lim; }
    // The window's frame rate: a shorter output period at once, a longer one only after it held for 2 s. DKB switches its own present interval between 1 and 2 (60 and
    // 30 fps) many times a minute, and each switch would change the panel's mode (120 <-> 60 Hz); the generated frames are paced by hold, not by the panel's rate
    double want = target > 0 ? 1.0 / target : period / (mult < 2 ? 2 : mult > 4 ? 4 : mult), tnow = mono_s();
    if (F.out_period <= 0 || want < F.out_period - 1e-4) { F.out_period = want; F.longer_since = 0; }
    else if (want > F.out_period + 1e-4) { if (!F.longer_since) F.longer_since = tnow; else if (tnow - F.longer_since >= 2.0) { F.out_period = want; F.longer_since = 0; } }
    else F.longer_since = 0;
    *out_period = F.out_period;
    vka_img *im = vka_tex_acquire(serial);
    if (!im) return 0;
    int cx = 0, cy = 0, cw = (int)im->w, ch = (int)im->h;
    if (crop && crop[2] > 0 && crop[3] > 0) { cx = crop[0]; cy = crop[1]; cw = crop[2]; ch = crop[3]; }
    if (im->rsc && crop && crop[2] > 0 && crop[3] > 0 && !vka_rs_rect(im, &cx, &cy, &cw, &ch)) { cx = cy = 0; cw = (int)im->w; ch = (int)im->h; }   // DM_RES_SCALE: the crop in a scaled window texture's pixels (the chain is then made at that size, as the present reads it)
    VkFormatProperties fp = {0}; vk.vkGetPhysicalDeviceFormatProperties(V.pd, im->f.vk, &fp);
    if (!im->inited || im->aspect != VK_IMAGE_ASPECT_COLOR_BIT || im->f.kind || im->samples != 1 || !(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT) || cw <= 0 || ch <= 0) {
        VRED_ONCE("frame generation: window texture serial %llu (format %#x) cannot be copied into the chain: not generating", (unsigned long long)im->serial, im->d.format);
        vka_tex_drop(im); F.warm_streak = 0; atomic_store(&g_state, 2); vka_fps_fg(2, 1); return 0;
    }
    // A window texture over an image of another format: copied bit for bit (both 32-bit formats, one sample) into the RGBA8 input (lsfg_chain.c LSFG_FORMAT), so the chain reads it in its own format.
    // Any other format has no such copy into the input: no frame generated
    VkFormat wv = own_fmt(im, format);
    if (wv && (wv != VK_FORMAT_R8G8B8A8_UNORM || !(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_TRANSFER_SRC_BIT) || !(im->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT))) {
        VRED_ONCE("frame generation: window texture serial %llu (NVN format %#x, VkFormat %d) shares an image of VkFormat %d (owner serial %llu) and cannot be copied into the chain in its own format: not generating",
                  (unsigned long long)serial, format, wv, im->f.vk, (unsigned long long)im->serial);
        vka_tex_drop(im); F.warm_streak = 0; atomic_store(&g_state, 2); vka_fps_fg(2, 1); return 0;
    }
    if (wv) { static int told; if (!told++) VLOG("frame generation: window texture serial %llu (NVN format %#x, VkFormat %d) shares an image of VkFormat %d (owner serial %llu): copied in its own format",
                                                (unsigned long long)serial, format, wv, im->f.vk, (unsigned long long)im->serial); }
    VkExtent2D e = {(uint32_t)cw, (uint32_t)ch};
    if (!F.built || F.ext.width != e.width || F.ext.height != e.height || (F.be->uses_flow && F.flow != flow)) {
        if (!rebuild(e, flow)) { vka_tex_drop(im); unavailable("%s", "the frame generation chain could not be made (see the [RED] lines)"); vka_fps_fg(-1, 1); return 0; }
    }
    F.pacer.decoupled = &nxhost_fps_decoupled && nxhost_fps_decoupled();   // the game's speed follows its measured rate (hle_fpslock.c sead_rate), not only held by the limiter
    F.pacer.min_base = (float)VKA_ENV("DM_LSFG_MIN_FPS", 30);   // its floor (live)
    // DM_VK_FG_REFRESH_CAP=0: no cap (a driver whose display timing reports a refresh the panel does not run at)
    uint64_t rns = VKA_ENV("DM_VK_FG_REFRESH_CAP", 1) ? vka_refresh_ns() : 0;
    uint64_t count = F.count;
    // break FIFO/display_timing slowdown feedback loop in vka_fg_pace_step
    vka_fg_pace_out po = vka_fg_pace_step(&F.pacer, &F.count, &F.warm_streak, LSFG_MAX_GENERATIONS, mult, target, period, rns, mono_s(), F.prev_ng, acq_s, game_wait_s);
    int warm = po.warm, capped = po.capped;
    size_t ng = po.ng;
    int still_on = VKA_ENV("DM_FG_STILL", 1) && st_init(), still_skip = 0, still_resume = 0;   // DUO: no generation while the picture is still (see st_init)
    if (!still_on) { if (S.skipping || S.resume || S.have_last) st_reset(); }
    else {
        st_poll();
        if (S.skipping && S.changed) { S.skipping = 0; S.resume = 1; S.run = 0;
            if (S.entered <= 8 || !(S.entered & 63)) VLOG("frame generation: the picture moves again after %u still game frames: generating from the next one", S.stills); }
        else if (!S.skipping && S.run >= STILL_RUN) { S.skipping = 1; S.stills = 0; S.entered++;
            if (S.entered <= 8 || !(S.entered & 63)) VLOG("frame generation: the picture is still (%d game frames unchanged): not generating until it changes (%u times so far)", STILL_RUN, S.entered); }
        S.changed = 0;
        if (S.skipping) { still_skip = 1; S.stills++; ng = 0; }
        else if (S.resume) { S.resume = 0; still_resume = 1; ng = 0; }
    }
    { static int was_thr, nthr;
      if (po.throttled && (!was_thr || nthr < 4) && nthr < 16) {
          nthr++;
          VLOG("frame generation: display backpressure detected (acq %.1f ms, game wait %.1f ms, smoothed %.1f ms -> %.1f ms, period %.1f ms)",
               acq_s * 1e3, game_wait_s * 1e3, F.pacer.smoothed_interval * 1e3, po.interval * 1e3, period * 1e3);
      }
      was_thr = po.throttled; }

    unsigned k = F.fi++ % (unsigned)F.be->slots;
    if (!F.fr[k].cb) {
        if (!F.pool) { VkCommandPoolCreateInfo pi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = V.qf}; vk.vkCreateCommandPool(V.dev, &pi, NULL, &F.pool); }
        VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = F.pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
        VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT};
        vk.vkAllocateCommandBuffers(V.dev, &ai, &F.fr[k].cb); vk.vkCreateFence(V.dev, &fi, NULL, &F.fr[k].fence);
    }
    if (F.fr[k].submitted) {
        VkResult wait = (VkResult)vka_fg_wait_bounded(fence_step, vka_hung, &F.fr[k].fence, VK_TIMEOUT);   // 100 ms steps until a GPU hang (vka_fg_pace.h)
        if (wait != VK_SUCCESS) {
            if (wait == VK_ERROR_DEVICE_LOST) vka_device_lost("vkWaitForFences on a frame generation submission");
            // The old input can still be in use. Skip the new one and leave the fence and command buffer for a later wait.
            vka_tex_drop(im); F.count = count; F.warm_streak = 0; F.pacer.issued = 0; F.prev_ng = 0;
            return 0;
        }
        ft_read(k, F.be->name);   // DUO: this slot's last frame generation GPU time
        fs_read(k);               // DUO: and its steps, when it was a timed one
        if (S.ok > 0) st_poll();  // DUO: and its still-check reading (done now), before the readback slot is written again
        if (S.ok > 0 && S.pend[k]) { S.pend[k] = 0; S.next = S.seq[k] + 1; }   // (a reading never left behind: the ones after it are read in order)
    }
    if (F.fr[k].held) { vka_tex_drop(F.fr[k].held); F.fr[k].held = NULL; }
    vk.vkResetFences(V.dev, 1, &F.fr[k].fence);
    VkCommandBuffer cb = F.fr[k].cb; vk.vkResetCommandBuffer(cb, 0);
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    vk.vkBeginCommandBuffer(cb, &bi);
    vka_barrier(cb);   // the replay's writes to the window texture, and the presents still reading the outputs (earlier submissions)
    if (k < NFG && ft_init()) { FT.reset(cb, FT.qp, 2 * k, 2); FT.write(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, FT.qp, 2 * k); }   // DUO: frame generation's GPU time
    fs_begin(cb, k, F.be == &EMUFLOW && ng > 0);   // DUO: DM_FG_STEPS, EmuFlow's steps
    if (F.be->begin) F.be->begin(cb);
    if (wv) {   // the same rectangle as the blit (1:1, no flip), without the read in the image's format
        VkImageCopy c = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {cx, cy, 0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {(uint32_t)cw, (uint32_t)ch, 1}};
        vk.vkCmdCopyImage(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, F.be->input(count), VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    } else {
        VkImageBlit b = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{cx, cy, 0}, {cx + cw, cy + ch, 1}}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {cw, ch, 1}}};
        vk.vkCmdBlitImage(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, F.be->input(count), VK_IMAGE_LAYOUT_GENERAL, 1, &b, VK_FILTER_NEAREST);
    }
    if (vka_fg_step_on) vka_fg_step(cb, FG_STEP_INPUT);   // DUO
    int thumb = 0;
    if (still_on && k < NFG) {   // DUO: the still check's thumbnail of this game frame (see st_init)
        VkImageMemoryBarrier ib = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = 0, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                                   .oldLayout = S.inited ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                   .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = S.img, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &ib);
        S.inited = 1;
        VkImageBlit tb = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{cx, cy, 0}, {cx + cw, cy + ch, 1}}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {ST_W, ST_H, 1}}};
        vk.vkCmdBlitImage(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, S.img, VK_IMAGE_LAYOUT_GENERAL, 1, &tb, VK_FILTER_LINEAR);
        VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT};
        vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
        VkBufferImageCopy bc = {.bufferOffset = (VkDeviceSize)k * ST_W * ST_H * 4, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {ST_W, ST_H, 1}};
        vk.vkCmdCopyImageToBuffer(cb, S.img, VK_IMAGE_LAYOUT_GENERAL, S.buf, 1, &bc);
        VkMemoryBarrier hb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
        vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &hb, 0, NULL, 0, NULL);
        thumb = 1;
        if (vka_fg_step_on) vka_fg_step(cb, FG_STEP_THUMB);   // DUO
    }
    // DUO: a still picture runs none of the backend's work (the input copy above stays, for the pair after it)
    if (!still_skip) ng = F.be->record(cb, k, count, warm, ng);   // the generated frames into F.out[0..ng): fewer when the backend could not record them
    vka_fg_step_on = 0;   // DUO
    vka_barrier(cb);   // the outputs for the presents after this
    if (k < NFG && FT.ok > 0) { FT.write(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, FT.qp, 2 * k + 1); FT.on[k] = 1; FT.ng[k] = (int)ng; }   // DUO
    vk.vkEndCommandBuffer(cb);
    VkPipelineStageFlags st = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkTimelineSemaphoreSubmitInfo ti = {VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, .waitSemaphoreValueCount = 1, .pWaitSemaphoreValues = &fence};
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .pNext = &ti, .waitSemaphoreCount = fence ? 1 : 0, .pWaitSemaphores = &V.tl, .pWaitDstStageMask = &st,
                       .commandBufferCount = 1, .pCommandBuffers = &cb};
    // The game frame done on the GPU before the queue lock is taken, as the present's own pre-wait (vka_present.c present_one): on Turnip/KGSL a submission that waits for
    // a timeline value still pending can block inside vkQueueSubmit with the lock held. The time is the game's GPU wait for the pacer (*wait_ns, present_main).
    // DM_VK_PRESENT_PREWAIT=0 turns this off too
    if (fence && !vka_hung() && VKA_ENV("DM_VK_PRESENT_PREWAIT", -1) != 0 && fence <= __atomic_load_n(&V.tl_queued, __ATOMIC_ACQUIRE)) {
        uint64_t t0 = now_ns(); VkResult vka_tl_wait(VkSemaphore s, uint64_t v, uint64_t timeout_ns); vka_tl_wait(V.tl, fence, vka_hang_ns()); *wait_ns = now_ns() - t0;
    }
    // A hang declared during that wait: no submit that waits for a value never signalled while holding the lock. The frame is dropped as a failed submit is
    if (vka_hung()) { vka_tex_drop(im); F.fr[k].submitted = 0; F.count = count; F.warm_streak = 0; F.pacer.issued = 0; F.prev_ng = 0; if (k < NFG) FT.on[k] = FS.n[k] = 0; return 0; }
    pthread_mutex_lock(&V.qmu); VkResult r = vk.vkQueueSubmit(V.q, 1, &si, F.fr[k].fence); pthread_mutex_unlock(&V.qmu);
    F.fr[k].submitted = r == VK_SUCCESS;   // teardown can release the held image without changing the fence
    F.fr[k].held = im;   // the window texture stays alive until this submission is done
    if (thumb && !r) { S.pend[k] = 1; S.seq[k] = S.sub++; }   // DUO: its still-check reading, taken in order once the fence is done
    if (k < NFG) FT.st[k] = still_skip;
    if (r == VK_ERROR_DEVICE_LOST) { vka_device_lost("a frame generation submission"); return 0; }
    if (r) {
        static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("frame generation submission %d", r);
        // No work will signal the reset fence or fill this input. Leave the slot idle and retry the same input index on the next game frame.
        vka_tex_drop(im); F.fr[k].held = NULL;
        F.count = count; F.warm_streak = 0; F.pacer.issued = 0; ng = 0;
        if (k < NFG) FT.on[k] = FS.n[k] = 0;   // DUO: no GPU time (nor steps) to read from this slot
    }
    { static int last, left; int d = VKA_ENV("DM_LSFG_DUMP", 0);   // (see fg_dump)
      if (d != last) { last = d; left = d > 0 ? d : 0; }
      if (left > 0 && (ng || F.be == &EMUFLOW)) { left--; fg_dump(k, count, ng); } }   // DUO: EmuFlow's chain images, generating or not
    for (size_t g = 0; g < ng; g++) gen[g] = F.out[g];
    F.prev_ng = ng;
    double interval = po.interval;
    if (ng) *hold = po.hold;
    int st2 = ng ? 1 : 2;
    static int was_capped;
    if (atomic_exchange(&g_state, st2) != st2 || (st2 == 2 && capped != was_capped)) {
        char why[96]; snprintf(why, sizeof why, "on, the display runs at %.0f Hz: no refresh left for a generated frame", rns ? 1e9 / (double)rns : 0.0);
        if (st2 == 2 && (still_skip || still_resume)) reason("%s", "on: the picture is still, no frame generated");   // DUO: DM_FG_STILL
        else reason("%s", st2 == 1 ? "generating" : capped ? why : "on, waiting for a steady frame rate");
        static int ncap; if (st2 == 2 && capped && ncap++ < 4) VLOG("frame generation: not generating, %s (game frame period %.1f ms, measured %.1f ms)", why + 4, period * 1e3, F.pacer.smoothed_interval * 1e3);
        static int logged; if (st2 == 1 && !logged) { logged = 1; VLOG("frame generation: first %zu generated frame(s), game frame interval %.1f ms", ng, interval * 1e3); }
    }
    was_capped = st2 == 2 && capped;
    vka_fps_fg(st2, (int)ng + 1);
    return (int)ng;
}
#endif
