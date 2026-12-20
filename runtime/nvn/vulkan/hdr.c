// HDR output (Video tab "HDR"). The game renders its 3D in floating point, tone-maps it into a 10-bit target (linear
// light), copies that into its picture, also 10 bits, smooths its edges (FXAA), draws its 2D over it and draws the whole
// into the sRGB image it presents. With HDR on:
// - those targets are RGBA16F instead (textures.c hdr_target; found by following the picture from the tone curve on:
//   exec.c hdr_note_pass), linear as they were - so what the game draws and blends there is the same, and values past 1
//   survive;
// - the tone curve's shoulder rises to the display's peak (hdr_patch_shader);
// - a frame is drawn into a linear FP16 composite, 1.0 = the HUD's white (the game's image, then the overlay menu,
//   drawn as SDR into an image of its own and laid over at that white), and written to the HDR swapchain at the end:
//   scRGB (FP16, linear, 1.0 = 80 nits) or HDR10 (BT.2020 primaries, PQ). device.c vk_frame_begin / vk_frame_end.
// - HUD brightness: the HUD's white is paper white times its percent (vk_hdr_ui_nits), and the patched tone curve
//   scales the world by paper white over that (vk_hdr_scene_gain), so the world stays at paper white while what the
//   game draws after it - the HUD, its menus and text - and the overlay menu follow.
// - SMAA and FSR (exec.c post_process) run on a PQ-encoded copy, in RGBA16F images.
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "vk.h"
#include "../../settings.h"

static bool g_frame_hdr;      // the frame being drawn is an HDR one (vk_hdr_frame_begin .. vk_hdr_frame_finish)
static TexBackend g_comp, g_ui;  // the frame's composite (RGBA16F) and the menus' SDR image, at the window's size

int vk_hdr_choose(const VkSurfaceFormatKHR *f, uint32_t n, VkSurfaceFormatKHR *out) {
    // (test) LARECOMP_HDR_TEST=1: HDR frames on the SDR swapchain - the whole HDR path, the composite shown as SDR at
    // the end (paper white = white, brighter clips): for a display without HDR; window shots as for real HDR
    static int test = -1;
    if (test < 0) test = getenv("LARECOMP_HDR_TEST") ? 1 : 0;
    if (test)
        for (uint32_t i = 0; i < n; i++)
            if (f[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR &&
                (f[i].format == VK_FORMAT_B8G8R8A8_UNORM || f[i].format == VK_FORMAT_R8G8B8A8_UNORM)) {
                *out = f[i];
                return HDR_OUT_TEST;
            }
    // scRGB first: linear like the composite (Windows composes in it). (test) LARECOMP_HDR_FORMAT=hdr10: HDR10 first
    const char *pref = getenv("LARECOMP_HDR_FORMAT");
    bool pq_first = pref && !strcmp(pref, "hdr10");
    for (uint32_t i = 0; i < n && !pq_first; i++)
        if (f[i].format == VK_FORMAT_R16G16B16A16_SFLOAT && f[i].colorSpace == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT) {
            *out = f[i];
            return HDR_OUT_SCRGB;
        }
    for (uint32_t i = 0; i < n; i++)
        if ((f[i].format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 || f[i].format == VK_FORMAT_A2R10G10B10_UNORM_PACK32) &&
            f[i].colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT) {
            *out = f[i];
            return HDR_OUT_PQ;
        }
    for (uint32_t i = 0; i < n && pq_first; i++)
        if (f[i].format == VK_FORMAT_R16G16B16A16_SFLOAT && f[i].colorSpace == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT) {
            *out = f[i];
            return HDR_OUT_SCRGB;
        }
    return HDR_OUT_NONE;
}

// The Video tab's HDR row: 0 the window's display takes no HDR (Windows: HDR off in its display settings), 1 it does,
// 2 the game's frames go out as HDR now
int vk_hdr_status(void) {
    if (g_vk.hdr_out == HDR_OUT_SCRGB || g_vk.hdr_out == HDR_OUT_PQ) return 2;
    return g_vk.hdr_offered ? 1 : 0;
}

// The game's tonemap shoulder rises to this (peak over paper white) while frames go out as HDR; 0: as the game's.
// exec.c stage_set hands it to every shader (rscale[64].z), the patched tonemapper reads it.
float vk_hdr_shoulder(void) {
    static int alt = -1;  // (test) LARECOMP_HDR_ALT=1: the game's own shoulder every other frame (A/B in one run)
    if (alt < 0) alt = getenv("LARECOMP_HDR_ALT") ? 1 : 0;
    if (alt && (vk_frame_counter() & 1)) return 0.0f;
    return g_vk.hdr_out ? (float)g_settings.hdr_peak / (float)g_settings.hdr_paper : 0.0f;
}

// Wide color (0..1) for the patched tonemapper while frames go out as HDR (rscale[64].w); 0: the game's colors
float vk_hdr_wide(void) { return g_vk.hdr_out ? g_settings.hdr_wide / 100.0f : 0.0f; }

// HUD brightness: what 1.0 in the game's image (and the composite) is, in nits - paper white for the world before
// (100%), the HUD's white now; the world is scaled to stay at paper white (rscale[64].y, the patched tonemapper)
float vk_hdr_ui_nits(void) { return (float)g_settings.hdr_paper * g_settings.hdr_hud / 100.0f; }
float vk_hdr_scene_gain(void) {
    return g_vk.hdr_out && g_settings.hdr_hud != 100 ? 100.0f / (float)g_settings.hdr_hud : 0.0f;
}

// ------------------------------------------------------------------ fullscreen passes of their own
// One sampler (binding 0); 64 bytes of push constants for both stages (present.vert's 32, then the fragment's)
static VkPipelineLayout g_layout;
static VkDescriptorSetLayout g_set_layout;

VkPipeline vk_hdr_pipeline(const char *vs, const char *fs, VkFormat fmt, bool blend) {
    static struct { const char *vs, *fs; VkFormat f; bool b; VkPipeline p; } cache[12];
    for (int i = 0; i < 12; i++)
        if (cache[i].p && cache[i].vs == vs && cache[i].fs == fs && cache[i].f == fmt && cache[i].b == blend) return cache[i].p;
    if (!g_layout) {
        VkDescriptorSetLayoutBinding b = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
        VkDescriptorSetLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &b};
        VK_CHECK(vkCreateDescriptorSetLayout(g_vk.dev, &li, NULL, &g_set_layout));
        VkPushConstantRange r = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 64};
        VkPipelineLayoutCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                         .pSetLayouts = &g_set_layout, .pushConstantRangeCount = 1, .pPushConstantRanges = &r};
        VK_CHECK(vkCreatePipelineLayout(g_vk.dev, &ci, NULL, &g_layout));
    }
    VkPipelineShaderStageCreateInfo stages[2] = {
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT,
         .module = vk_builtin_shader(vs), .pName = "main"},
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
         .module = vk_builtin_shader(fs), .pName = "main"}};
    VkPipelineVertexInputStateCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                 .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineViewportStateCreateInfo vps = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
    VkPipelineRasterizationStateCreateInfo rs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                 .polygonMode = VK_POLYGON_MODE_FILL, .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                               .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineColorBlendAttachmentState cba = {.colorWriteMask = 0xF};
    if (blend)  // (premultiplied: the menus' image)
        cba = (VkPipelineColorBlendAttachmentState){
            .blendEnable = VK_TRUE, .srcColorBlendFactor = VK_BLEND_FACTOR_ONE, .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
            .colorBlendOp = VK_BLEND_OP_ADD, .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
            .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, .alphaBlendOp = VK_BLEND_OP_ADD, .colorWriteMask = 0xF};
    VkPipelineColorBlendStateCreateInfo cb = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1,
                                              .pAttachments = &cba};
    VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dy = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2, .pDynamicStates = dyn};
    VkPipelineRenderingCreateInfo ri = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = 1,
                                        .pColorAttachmentFormats = &fmt};
    VkPipelineDepthStencilStateCreateInfo ds = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkGraphicsPipelineCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &ri, .stageCount = 2,
                                       .pStages = stages, .pVertexInputState = &vi, .pInputAssemblyState = &ia, .pViewportState = &vps,
                                       .pRasterizationState = &rs, .pMultisampleState = &ms, .pDepthStencilState = &ds,
                                       .pColorBlendState = &cb, .pDynamicState = &dy, .layout = g_layout};
    VkPipeline p;
    VK_CHECK(vkCreateGraphicsPipelines(g_vk.dev, g_vk.pcache, 1, &pi, NULL, &p));
    for (int i = 0; i < 12; i++)
        if (!cache[i].p) { cache[i].vs = vs, cache[i].fs = fs, cache[i].f = fmt, cache[i].b = blend, cache[i].p = p; break; }
    return p;
}

// One draw of a fullscreen triangle with `p` (inside a rendering), sampling src; pc: 16 floats (vertex 0-7,
// fragment 8-15). The viewport is the caller's.
void vk_hdr_draw(VkCommandBuffer cb, VkPipeline p, VkImageView src, const float pc[16]) {
    VkDescriptorSet ds = vk_alloc_set(g_set_layout);
    VkDescriptorImageInfo ii = {vk_default_sampler(true), src, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet w = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = 0, .descriptorCount = 1,
                              .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii};
    vkUpdateDescriptorSets(g_vk.dev, 1, &w, 0, NULL);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_layout, 0, 1, &ds, 0, NULL);
    vkCmdPushConstants(cb, g_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 64, pc);
    vkCmdDraw(cb, 3, 1, 0, 0);
}

// ------------------------------------------------------------------ the frame
static void frame_image(TexBackend *d, VkFormat f, uint32_t w, uint32_t h) {  // (re)made at the window's size
    if (d->image && (d->width != w || d->height != h || d->format != f)) {
        vk_views_forget(d);
        vk_defer_image(d->image, d->mem);
        d->image = VK_NULL_HANDLE, d->mem = VK_NULL_HANDLE;
    }
    if (d->image) return;
    VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = f,
                            .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                            .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    VK_CHECK(vmaCreateImage(g_vk.vma, &ci, &ai, &d->image, &d->mem, NULL));
    d->format = f, d->width = w, d->height = h, d->depth = 1, d->layers = 1, d->levels = 1, d->samples = 1;
    d->aspect = VK_IMAGE_ASPECT_COLOR_BIT, d->base_type = VK_IMAGE_VIEW_TYPE_2D;
    vk_image_init_layout(vk_cmd(), d->image, d->aspect);
}

static VkImageView frame_view(TexBackend *d) {
    static const VkComponentMapping id = {0};
    return vk_image_view(d, VK_IMAGE_VIEW_TYPE_2D, d->format, 0, 1, 0, 1, id, VK_IMAGE_ASPECT_COLOR_BIT);
}

static void begin_in(VkCommandBuffer cb, VkImageView v, VkFormat fmt, VkImageLayout layout, VkExtent2D ext, VkAttachmentLoadOp load,
                     const float clear[4]) {
    VkRenderingAttachmentInfo ca = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = v,
                                    .imageLayout = layout, .loadOp = load, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    if (clear) memcpy(ca.clearValue.color.float32, clear, 16);
    VkRenderingInfo ri = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, ext}, .layerCount = 1,
                          .colorAttachmentCount = 1, .pColorAttachments = &ca};
    vk_begin_rendering(cb, &ri, &fmt, VK_FORMAT_UNDEFINED, 1);
    VkViewport vp = {0, 0, (float)ext.width, (float)ext.height, 0, 1};
    VkRect2D sc = {{0, 0}, ext};
    vkCmdSetViewport(cb, 0, 1, &vp);
    vkCmdSetScissor(cb, 0, 1, &sc);
}

static void begin(VkCommandBuffer cb, TexBackend *d, VkExtent2D ext, VkAttachmentLoadOp load, const float clear[4]) {
    begin_in(cb, frame_view(d), d->format, VK_IMAGE_LAYOUT_GENERAL, ext, load, clear);  // (the images here stay in GENERAL, as the game's do)
}

bool vk_hdr_frame(void) { return g_frame_hdr; }

// device.c vk_frame_begin, an HDR swapchain: the frame's rendering begins in the composite
void vk_hdr_frame_begin(VkCommandBuffer cb, const float clear[4]) {
    frame_image(&g_comp, VK_FORMAT_R16G16B16A16_SFLOAT, g_vk.sc_extent.width, g_vk.sc_extent.height);
    // (the frame's pipelines now: one made inside a rendering crashed the NVIDIA driver, exec.c post_pass)
    vk_hdr_pipeline("present.vert", "present_hdr.frag", VK_FORMAT_R16G16B16A16_SFLOAT, false);
    vk_hdr_pipeline("post.vert", "hdr_ui.frag", VK_FORMAT_R16G16B16A16_SFLOAT, true);
    vk_hdr_pipeline("post.vert", "hdr_out.frag", g_vk.sc_format, false);
    vk_full_barrier(cb);
    begin(cb, &g_comp, g_vk.sc_extent, VK_ATTACHMENT_LOAD_OP_CLEAR, clear);
    g_frame_hdr = true;
}

// vk_frame_suspend / resume: the frame's rendering again, keeping what was drawn
void vk_hdr_frame_resume(VkCommandBuffer cb) { begin(cb, &g_comp, g_vk.sc_extent, VK_ATTACHMENT_LOAD_OP_LOAD, NULL); }

// The overlay menu (ImGui: in the SDR swapchain's format) into an image of its own, then over the composite
void vk_hdr_menu_begin(VkCommandBuffer cb) {
    vkCmdEndRendering(cb);
    frame_image(&g_ui, g_vk.sdr_format, g_vk.sc_extent.width, g_vk.sc_extent.height);
    vk_full_barrier(cb);
    static const float none[4] = {0, 0, 0, 0};
    begin(cb, &g_ui, g_vk.sc_extent, VK_ATTACHMENT_LOAD_OP_CLEAR, none);
}

void vk_hdr_menu_end(VkCommandBuffer cb) {
    vkCmdEndRendering(cb);
    vk_full_barrier(cb);
    vk_hdr_frame_resume(cb);
    VkPipeline p = vk_hdr_pipeline("post.vert", "hdr_ui.frag", VK_FORMAT_R16G16B16A16_SFLOAT, true);
    float pc[16] = {0};
    vk_hdr_draw(cb, p, frame_view(&g_ui), pc);
}

// device.c vk_frame_end: the composite (its rendering ended) into the swapchain image (in COLOR_ATTACHMENT_OPTIMAL),
// in its color space
void vk_hdr_frame_finish(VkCommandBuffer cb, VkImageView sc_view) {
    vk_full_barrier(cb);
    begin_in(cb, sc_view, g_vk.sc_format, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, g_vk.sc_extent, VK_ATTACHMENT_LOAD_OP_DONT_CARE, NULL);
    VkPipeline p = vk_hdr_pipeline("post.vert", "hdr_out.frag", g_vk.sc_format, false);
    float pc[16] = {0};
    pc[8] = (float)g_vk.hdr_out, pc[9] = vk_hdr_ui_nits(), pc[10] = (float)g_settings.hdr_peak;
    pc[11] = (float)g_settings.hdr_paper;
    vk_hdr_draw(cb, p, frame_view(&g_comp), pc);
    vkCmdEndRendering(cb);
    g_frame_hdr = false;
}

// A window screenshot of an HDR frame: the composite read back (call before vk_hdr_frame_finish's submission).
// extra: bytes more in the same readback, after the composite's (vk_readback has one buffer: a second call reuses it)
VkSpan vk_hdr_shot_copy(VkCommandBuffer cb, uint64_t extra) {
    uint32_t w = g_comp.width, h = g_comp.height;
    VkSpan out = vk_readback((uint64_t)w * h * 8 + extra);
    vk_full_barrier(cb);
    VkBufferImageCopy rg = {.bufferOffset = out.off, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {w, h, 1}};
    vkCmdCopyImageToBuffer(cb, g_comp.image, VK_IMAGE_LAYOUT_GENERAL, out.buf, 1, &rg);
    return out;
}

static float half_to_float(uint16_t h) {
    uint32_t s = (uint32_t)(h & 0x8000) << 16, e = (h >> 10) & 0x1F, m = h & 0x3FF, f;
    if (e == 0) { float d = m * 5.9604644775390625e-8f; return s ? -d : d; }
    f = e == 31 ? s | 0x7F800000u | (m << 13) : s | ((e + 112) << 23) | (m << 13);
    float r;
    memcpy(&r, &f, 4);
    return r;
}

// ... then (its submission done) as an 8-bit sRGB picture of the SDR range (paper white = white; brighter clips; the
// HUD at its HUD brightness),
// written to rgba; the brightest pixel in nits is logged (how far the highlights went past paper white), and how much
// of the window has colors past BT.709 and past DCI-P3 (Wide color; as the Steam Deck's HDR analysis counts them).
// (test) LARECOMP_HDR_GAMUT_SHOT=1: the picture as a map of that instead - gray inside BT.709, green past it (inside
// DCI-P3), red past DCI-P3
void vk_hdr_shot_convert(const VkSpan *s, uint8_t *rgba, uint32_t *w, uint32_t *h) {
    *w = g_comp.width, *h = g_comp.height;
    const uint16_t *px = s->ptr;
    static int gamut_map = -1;
    if (gamut_map < 0) gamut_map = getenv("LARECOMP_HDR_GAMUT_SHOT") ? 1 : 0;
    float peak = 0, ui = vk_hdr_ui_nits() / (float)g_settings.hdr_paper;  // (the composite's 1.0 over paper white)
    uint64_t over = 0, past709 = 0, pastp3 = 0, bad = 0, n = (uint64_t)*w * *h;
    for (uint64_t i = 0; i < n; i++) {
        float c[3], l;
        for (int k = 0; k < 3; k++) c[k] = half_to_float(px[i * 4 + k]) * ui;
        if (!isfinite(c[0]) || !isfinite(c[1]) || !isfinite(c[2])) bad++;
        l = 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2];
        if (l > peak) peak = l;
        if (l > 1.0f) over++;
        // (BT.709 -> P3, D65; a channel below a small part of the luminance: past that gamut)
        float tol = -0.002f * (l > 0.01f ? l : 0.01f);
        float p3[3] = {0.8224621f * c[0] + 0.1775380f * c[1], 0.0331941f * c[0] + 0.9668058f * c[1],
                       0.0170827f * c[0] + 0.0723974f * c[1] + 0.9105199f * c[2]};
        int gam = fminf(p3[0], fminf(p3[1], p3[2])) < tol ? 2 : fminf(c[0], fminf(c[1], c[2])) < tol ? 1 : 0;
        past709 += gam > 0, pastp3 += gam > 1;
        if (gamut_map) {
            float v = l < 0 ? 0 : l > 1 ? 1 : l;
            uint8_t g8 = (uint8_t)lroundf(40 + 120 * sqrtf(v));
            rgba[i * 4 + 0] = gam == 2 ? 255 : g8, rgba[i * 4 + 1] = gam == 1 ? 255 : gam == 2 ? 40 : g8;
            rgba[i * 4 + 2] = gam ? 40 : g8, rgba[i * 4 + 3] = 255;
            continue;
        }
        for (int k = 0; k < 3; k++) {
            float v = c[k] < 0 ? 0 : c[k] > 1 ? 1 : c[k];
            v = v <= 0.0031308f ? v * 12.92f : 1.055f * powf(v, 1 / 2.4f) - 0.055f;
            rgba[i * 4 + k] = (uint8_t)lroundf(v * 255);
        }
        rgba[i * 4 + 3] = 255;
    }
    LOG("[hdr] shot: brightest %.0f nits (paper white %d, peak %d, HUD %d%%), %.2f%% of the window past paper white\n",
        peak * g_settings.hdr_paper, g_settings.hdr_paper, g_settings.hdr_peak, g_settings.hdr_hud,
        100.0 * over / (n ? n : 1));
    LOG("[hdr] shot: wide color %d%% - %.2f%% of the window past BT.709, %.2f%% past DCI-P3%s\n", g_settings.hdr_wide,
        100.0 * past709 / (n ? n : 1), 100.0 * pastp3 / (n ? n : 1), bad ? " - and pixels that aren't numbers!" : "");
    if (bad) LOG("[hdr] shot: %llu pixels aren't numbers (NaN / infinite)\n", (unsigned long long)bad);
}

// ... and the window image itself, as the display gets it (a shot's check: device.c copies it after the final pass):
// decoded from scRGB / HDR10, its brightest pixel in nits is logged next to the composite's
void vk_hdr_shot_check(const VkSpan *s, uint32_t w, uint32_t h) {
    float peak = 0;
    for (uint64_t i = 0, n = (uint64_t)w * h; i < n; i++) {
        float nits = 0;
        if (g_vk.hdr_out == HDR_OUT_SCRGB) {
            const uint16_t *p = (const uint16_t *)s->ptr + i * 4;
            nits = 80 * (0.2126f * half_to_float(p[0]) + 0.7152f * half_to_float(p[1]) + 0.0722f * half_to_float(p[2]));
        } else if (g_vk.hdr_out == HDR_OUT_PQ) {
            uint32_t v = ((const uint32_t *)s->ptr)[i], c[3] = {v & 1023, (v >> 10) & 1023, (v >> 20) & 1023};
            float l[3];
            for (int k = 0; k < 3; k++) {  // (PQ to nits, BT.2020: luminance weights of its own)
                float e = c[k] / 1023.0f, p = powf(e, 1 / 78.84375f);
                l[k] = 10000 * powf(fmaxf(p - 0.8359375f, 0) / (18.8515625f - 18.6875f * p), 1 / 0.1593017578125f);
            }
            if (g_vk.sc_format == VK_FORMAT_A2R10G10B10_UNORM_PACK32) { float t = l[0]; l[0] = l[2]; l[2] = t; }
            nits = 0.2627f * l[0] + 0.6780f * l[1] + 0.0593f * l[2];
        }
        if (nits > peak) peak = nits;
    }
    LOG("[hdr] shot: the window image (%s) - brightest %.0f nits\n", g_vk.hdr_out == HDR_OUT_SCRGB ? "scRGB" : "HDR10", peak);
}

// ------------------------------------------------------------------ the game's tone curve
// The tone-mapping passes (one shader and a few variants: a vignette, a tint) put the exposed scene color x through Gran
// Turismo's curve, per channel: a toe below cb7[0].z, a line, and from S0 = cb7[1].y a shoulder
//   P - (P - S1) * exp(CP * (x - S0)),  P = cb7[0].x, P - S1 = cb7[1].z, CP = cb7[1].w = -slope / (P - S1)
// that nears P, above white - and is then cut off at white (saturate, and the 10-bit target). Patched, with HDR on (rscale[64].z:
// the display's peak over paper white) P is that peak, the rest of the shoulder made to leave the line at S0 as before:
// up to there nothing changes, and what was cut off (hdr_sat: no more) has room to the display's brightest. With HDR off
// (0) the curve is the game's, to the bit.
// Then, for the world only (the 2D is drawn over it later, with its own colors), both 0 with HDR off:
// - Wide color (rscale[64].w, 0..1): the game's colors are all inside BT.709. The color's channels are taken as BT.2020's
//   - as a wide-gamut screen shows an ordinary picture nothing corrects, Unreal's "ExpandGamut" - at its own luminance,
//   mixed in by the amount times how saturated it is (p: 0 gray, 1 on BT.709's edge; full from p 0.4). Grays stay gray,
//   the brightness stays, hues move a little, nothing goes past BT.2020's edge. Past BT.709 is a channel below 0.
// - HUD brightness's scale (rscale[64].y): the image's 1.0 is the HUD's white then, the world stays at paper white.
static const char k_tm_funcs[] =
    "float hdr_tm(int i) {\n"
    "  float P = as_f(cb7[0][0]), d = as_f(cb7[1][2]), k = as_f(cb7[1][3]), hk = rscale[64][2];\n"
    "  if (hk > 0.0f && d > 0.0f) { float s1 = P - d, e = max(hk - s1, 0.1f); k *= d / e; d = e; P = s1 + e; }\n"
    "  return i == 0 ? P : i == 1 ? d : k;\n"
    "}\n"
    "float hdr_sat(float v) { return rscale[64][2] > 0.0f ? (isnan(v) ? 0.0f : max(v, 0.0f)) : saturate(v); }\n"
    "vec3 hdr_world(vec3 c) {\n"
    "  if (rscale[64][1] > 0.0f) c *= rscale[64][1];\n"
    "  float w = rscale[64][3], y = dot(c, vec3(0.2126f, 0.7152f, 0.0722f));\n"
    "  float p = y > 1e-6f ? 1.0f - min(c.x, min(c.y, c.z)) / y : 0.0f;\n"
    "  if (!(w > 0.0f) || !(p > 0.0f) || p > 1.0f) return c;\n"
    "  vec3 e = mat3(1.6604910f, -0.1245505f, -0.0181508f, -0.5876411f, 1.1328999f, -0.1005789f, -0.0728499f, -0.0083494f, 1.1187297f) * c;\n"
    "  float ye = dot(e, vec3(0.2126f, 0.7152f, 0.0722f));\n"
    "  if (ye > 1e-6f) e *= y / ye;\n"
    "  return mix(c, e, w * smoothstep(0.0f, 0.4f, p));\n"
    "}\n";
static char *put(char *p, const char *s, size_t n) { memcpy(p, s, n); return p + n; }

// A fragment shader's GLSL, patched when it's the tone curve
bool hdr_patch_shader(char **src) {
    const char *s = *src, *mainp = strstr(s, "void main() {\n");
    if (!mainp || !strstr(s, "uniform sampler2D t0;")) return false;
    size_t n = strlen(s);
    static const char out0[] = "  c0[0] = as_f(r0);";
    const char *out = strstr(mainp, out0);
    bool tone = out && strstr(mainp, "0x3fb8aa3bu") && strstr(mainp, "cb3[9][0]") && strstr(mainp, "cb7[0][0]") &&
                strstr(mainp, "cb7[1][1]") && strstr(mainp, "cb7[1][2]") && strstr(mainp, "cb7[1][3]") && !strstr(s, "uniform sampler2D t1;");
    if (!tone) return false;
    {   // (its three constants through hdr_tm, the curve's result through hdr_sat, the outputs through hdr_world)
        static const struct { const char *from, *to; } k[3] = {
            {"cb7[0][0]", "as_u(hdr_tm(0))"}, {"cb7[1][2]", "as_u(hdr_tm(1))"}, {"cb7[1][3]", "as_u(hdr_tm(2))"}};
        static const char decl[] = "layout(std140, set = 1, binding = 18) uniform RScale { vec4 rscale[65]; };\n";
        static const char world[] = "  { vec3 w = hdr_world(vec3(as_f(r0), as_f(r1), as_f(r2))); r0 = as_u(w.x); r1 = as_u(w.y); r2 = as_u(w.z); }\n";
        char *d = malloc(n + sizeof decl + sizeof k_tm_funcs + sizeof world + 64 * 16), *p = d;
        p = put(p, s, (size_t)(mainp - s));
        if (!strstr(s, "uniform RScale")) p = put(p, decl, sizeof decl - 1);
        p = put(p, k_tm_funcs, sizeof k_tm_funcs - 1);
        int swaps = 0;
        for (const char *q = mainp; *q;) {
            int i = 0;
            while (i < 3 && strncmp(q, k[i].from, 9)) i++;
            if (i < 3 && swaps < 64) p = put(p, k[i].to, strlen(k[i].to)), q += 9, swaps++;
            else if (!strncmp(q, "saturate(fma(", 13)) p = put(p, "hdr_sat(fma(", 12), q += 13;  // (the toe's are of products)
            else {
                if (q == out) p = put(p, world, sizeof world - 1);
                *p++ = *q++;
            }
        }
        *p = 0;
        free(*src);
        *src = d;
        return true;
    }
}
