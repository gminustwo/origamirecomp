// Advanced tab "Force maximum GPU clocks" (Eden's Force maximum clocks): a graphics card lowers its clocks when it has
// little to do and takes a moment to raise them again, so a frame after a light stretch can miss its time. While the
// setting is on, a thread keeps a second, tiny Vulkan device on the same card busy with a small compute loop (one
// workgroup, at the lowest queue priority, half a millisecond at a time with a pause between), and the card stays
// at its top clocks. It costs power and heat, not frame time. Started with the renderer (device.c vk_turbo_start); it
// follows the setting by itself. Not on the OpenGL path.
#include <pthread.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "vk.h"
#include "shaders.h"
#include "../maxwell/shader.h"
#include "../../platform.h"
#include "../../rt.h"
#include "../../settings.h"

typedef struct {
    VkDevice dev;
    VkQueue q;
    VkBuffer buf;
    VkDeviceMemory mem;
    VkDescriptorSetLayout dsl;
    VkPipelineLayout pl;
    VkPipeline pipe;
    VkDescriptorPool dp;
    VkCommandPool cp;
    VkCommandBuffer cb;
    VkFence fence;
} Turbo;

static void turbo_down(Turbo *t) {
    if (!t->dev) return;
    vkDeviceWaitIdle(t->dev);
    if (t->fence) vkDestroyFence(t->dev, t->fence, NULL);
    if (t->cp) vkDestroyCommandPool(t->dev, t->cp, NULL);
    if (t->dp) vkDestroyDescriptorPool(t->dev, t->dp, NULL);
    if (t->pipe) vkDestroyPipeline(t->dev, t->pipe, NULL);
    if (t->pl) vkDestroyPipelineLayout(t->dev, t->pl, NULL);
    if (t->dsl) vkDestroyDescriptorSetLayout(t->dev, t->dsl, NULL);
    if (t->buf) vkDestroyBuffer(t->dev, t->buf, NULL);
    if (t->mem) vkFreeMemory(t->dev, t->mem, NULL);
    vkDestroyDevice(t->dev, NULL);
    memset(t, 0, sizeof *t);
}

static bool turbo_up(Turbo *t) {
    float prio = 0.0f;
    VkDeviceQueueCreateInfo qi = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = g_vk.qfam,
                                  .queueCount = 1, .pQueuePriorities = &prio};
    VkDeviceCreateInfo di = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qi};
    if (vkCreateDevice(g_vk.phys, &di, NULL, &t->dev) != VK_SUCCESS) { t->dev = VK_NULL_HANDLE; return false; }
    vkGetDeviceQueue(t->dev, g_vk.qfam, 0, &t->q);
    // a small storage buffer for the loop to write (so the work isn't optimized away)
    VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 1024, .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT};
    if (vkCreateBuffer(t->dev, &bi, NULL, &t->buf) != VK_SUCCESS) return false;
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(t->dev, t->buf, &mr);
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(g_vk.phys, &mp);
    uint32_t type = UINT32_MAX;
    for (uint32_t i = 0; i < mp.memoryTypeCount && type == UINT32_MAX; i++)
        if ((mr.memoryTypeBits >> i & 1) && (mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) type = i;
    for (uint32_t i = 0; i < mp.memoryTypeCount && type == UINT32_MAX; i++)
        if (mr.memoryTypeBits >> i & 1) type = i;
    VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = type};
    if (type == UINT32_MAX || vkAllocateMemory(t->dev, &ai, NULL, &t->mem) != VK_SUCCESS) return false;
    vkBindBufferMemory(t->dev, t->buf, t->mem, 0);
    VkDescriptorSetLayoutBinding b = {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &b};
    if (vkCreateDescriptorSetLayout(t->dev, &li, NULL, &t->dsl) != VK_SUCCESS) return false;
    VkPipelineLayoutCreateInfo pli = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &t->dsl};
    if (vkCreatePipelineLayout(t->dev, &pli, NULL, &t->pl) != VK_SUCCESS) return false;
    static const char *src =
        "#version 450\n"
        "layout(local_size_x = 64) in;\n"
        "layout(std430, set = 0, binding = 0) buffer B { uint v[]; } b;\n"
        "void main() {\n"
        "  uint x = b.v[gl_LocalInvocationIndex] + gl_LocalInvocationIndex;\n"
        "  for (int i = 0; i < 131072; i++) x = x * 1664525u + 1013904223u;\n"
        "  b.v[gl_LocalInvocationIndex] = x;\n"
        "}\n";
    size_t nw = 0;
    uint32_t *spv = vk_glsl_to_spirv(src, STAGE_COMPUTE, "turbo.comp", &nw);
    if (!spv) return false;
    VkShaderModuleCreateInfo mi = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = nw * 4, .pCode = spv};
    VkShaderModule sm;
    VkResult r = vkCreateShaderModule(t->dev, &mi, NULL, &sm);
    free(spv);
    if (r != VK_SUCCESS) return false;
    VkComputePipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                      .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = sm, .pName = "main"},
                                      .layout = t->pl};
    r = vkCreateComputePipelines(t->dev, VK_NULL_HANDLE, 1, &ci, NULL, &t->pipe);
    vkDestroyShaderModule(t->dev, sm, NULL);
    if (r != VK_SUCCESS) return false;
    VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1};
    VkDescriptorPoolCreateInfo dpi = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &ps};
    if (vkCreateDescriptorPool(t->dev, &dpi, NULL, &t->dp) != VK_SUCCESS) return false;
    VkDescriptorSet ds;
    VkDescriptorSetAllocateInfo dai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = t->dp,
                                       .descriptorSetCount = 1, .pSetLayouts = &t->dsl};
    if (vkAllocateDescriptorSets(t->dev, &dai, &ds) != VK_SUCCESS) return false;
    VkDescriptorBufferInfo dbi = {t->buf, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet w = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = 0, .descriptorCount = 1,
                              .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &dbi};
    vkUpdateDescriptorSets(t->dev, 1, &w, 0, NULL);
    VkCommandPoolCreateInfo cpi = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = g_vk.qfam};
    if (vkCreateCommandPool(t->dev, &cpi, NULL, &t->cp) != VK_SUCCESS) return false;
    VkCommandBufferAllocateInfo cai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = t->cp,
                                       .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    if (vkAllocateCommandBuffers(t->dev, &cai, &t->cb) != VK_SUCCESS) return false;
    VkCommandBufferBeginInfo cbi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    vkBeginCommandBuffer(t->cb, &cbi);
    vkCmdBindPipeline(t->cb, VK_PIPELINE_BIND_POINT_COMPUTE, t->pipe);
    vkCmdBindDescriptorSets(t->cb, VK_PIPELINE_BIND_POINT_COMPUTE, t->pl, 0, 1, &ds, 0, NULL);
    vkCmdDispatch(t->cb, 1, 1, 1);
    vkEndCommandBuffer(t->cb);
    VkFenceCreateInfo fi = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    return vkCreateFence(t->dev, &fi, NULL, &t->fence) == VK_SUCCESS;
}

static void *turbo_thread(void *arg) {
    (void)arg;
    Turbo t = {0};
    bool failed = false;
    uint64_t busy = 0, runs = 0, since = 0;
    for (;;) {
        if (!g_settings.gpu_max_clocks || failed) {
            if (t.dev) {
                turbo_down(&t);
                LOG("[vk] GPU clocks: no longer held at maximum\n");
            }
            plat_sleep_until_ns(plat_now_ns() + 200000000ull);
            continue;
        }
        if (!t.dev) {
            if (!turbo_up(&t)) {
                turbo_down(&t);
                failed = true;
                LOG("[vk] GPU clocks: can't hold them at maximum (a second device on this GPU didn't start)\n");
                continue;
            }
            LOG("[vk] GPU clocks: held at maximum (a small compute loop on a second device, lowest priority)\n");
            since = plat_now_ns(), busy = runs = 0;
        }
        uint64_t t0 = plat_now_ns();
        VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &t.cb};
        if (vkQueueSubmit(t.q, 1, &si, t.fence) != VK_SUCCESS ||
            vkWaitForFences(t.dev, 1, &t.fence, VK_TRUE, 1000000000ull) != VK_SUCCESS) {
            failed = true;
            LOG("[vk] GPU clocks: the loop stopped (its device failed)\n");
            continue;
        }
        vkResetFences(t.dev, 1, &t.fence);
        uint64_t d = plat_now_ns() - t0;
        busy += d, runs++;
        if (plat_now_ns() - since > 60000000000ull) {  // (once a minute: how long a go takes - the GPU's clock shows in it)
            LOG("[vk] GPU clocks: %llu loops in the last minute, %.2f ms each\n", (unsigned long long)runs,
                runs ? busy / 1e6 / runs : 0.0);
            since = plat_now_ns(), busy = runs = 0;
        }
        // (a pause as long as the work, at least 0.5 ms: the card sees steady work, the CPU thread mostly sleeps)
        plat_sleep_until_ns(plat_now_ns() + (d > 500000 ? d : 500000));
    }
    return NULL;
}

void vk_turbo_start(void) {
    static bool started;
    if (started || g_vk.gl) return;
    started = true;
    pthread_t th;
    pthread_create(&th, NULL, turbo_thread, NULL);
    pthread_detach(th);
}
