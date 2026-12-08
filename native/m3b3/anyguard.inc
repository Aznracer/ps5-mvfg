/* anyguard.inc - the ghost fix for games other than GTA VI (2026-12-08, AI-assisted). Included by loop_label_inline.inc
 * after lsfg_hdr.inc. GTA VI's Guard takes the player from the real frame inside her outline, which the game's own
 * data gives; another game gives no outline, so this pass works from the pictures alone (anyguard.comp): where the two
 * real frames agree (a third-person character the camera keeps in place) and the generated pixel does not, LSFG
 * invented it - the real frames' pixel is put back. 2026-12-08 first try (a blend test where the frames differ) hit
 * the whole background in a camera turn and missed the head: replaced. Recorded right after LSFG's passes, on each generated frame of the block.
 *
 * Per game, live: /data/ps5-fg/switches/ghostfix-<title ID> turns it on, ghostfix-debug-<title ID> tints what it
 * replaces (magenta: a still place, cyan: a cross-fade at a moving edge), to judge it. The views are LSFG's own (frames and outputs): with 10-bit buffers lsfg_hdr.inc has
 * put the 2_10_10_10 words on them for this block, so the pass reads and writes decoded colours either way. */

#include "anyguard_spv.h"

#define AG_LOG "/data/ps5-fg/logs/ps5-worker.txt"
static bool g_ag_ready = false, g_ag_tried = false;
static VkDevice g_ag_device = VK_NULL_HANDLE;
static VkPipeline g_ag_pipe = VK_NULL_HANDLE;
static VkPipelineLayout g_ag_playout = VK_NULL_HANDLE;
static VkDescriptorSetLayout g_ag_dsl = VK_NULL_HANDLE;
static VkDescriptorPool g_ag_pool = VK_NULL_HANDLE;
static VkDescriptorSet g_ag_set[2] = {};
static uint64_t g_ag_blocks = 0, g_ag_passes = 0;
static bool g_ag_on_logged = false, g_ag_was_on = false, g_ag_was_dbg = false;

struct ag_push
{
    uint32_t w, h;
    float t, still, bad;
    uint32_t debug;
    float move, fade;
};

static void ag_init(VkDevice device)
{
    g_ag_tried = true;
    g_ag_device = device;
    VkShaderModuleCreateInfo smi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    smi.codeSize = g_anyguard_spv_words * 4;
    smi.pCode = g_anyguard_spv;
    VkShaderModule module = VK_NULL_HANDLE;
    VkResult r = vkCreateShaderModule(device, &smi, nullptr, &module);
    VkDescriptorSetLayoutBinding b[4] = {};
    for (uint32_t i = 0; i < 4; i++)
    {
        b[i].binding = i;
        b[i].descriptorType = i == 3 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        b[i].descriptorCount = 1;
        b[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    VkDescriptorSetLayoutCreateInfo lci = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    lci.bindingCount = 4;
    lci.pBindings = b;
    if (r == VK_SUCCESS)
        r = vkCreateDescriptorSetLayout(device, &lci, nullptr, &g_ag_dsl);
    VkPushConstantRange pcr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(ag_push)};
    VkPipelineLayoutCreateInfo pci = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pci.setLayoutCount = 1;
    pci.pSetLayouts = &g_ag_dsl;
    pci.pushConstantRangeCount = 1;
    pci.pPushConstantRanges = &pcr;
    if (r == VK_SUCCESS)
        r = vkCreatePipelineLayout(device, &pci, nullptr, &g_ag_playout);
    VkComputePipelineCreateInfo cpi = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    cpi.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cpi.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cpi.stage.module = module;
    cpi.stage.pName = "main";
    cpi.layout = g_ag_playout;
    cpi.basePipelineIndex = -1;
    if (r == VK_SUCCESS)
        r = vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &cpi, nullptr, &g_ag_pipe);
    VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 6}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2}};
    VkDescriptorPoolCreateInfo dpi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dpi.maxSets = 2;
    dpi.poolSizeCount = 2;
    dpi.pPoolSizes = ps;
    if (r == VK_SUCCESS)
        r = vkCreateDescriptorPool(device, &dpi, nullptr, &g_ag_pool);
    const VkDescriptorSetLayout layouts[2] = {g_ag_dsl, g_ag_dsl};
    VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = g_ag_pool;
    ai.descriptorSetCount = 2;
    ai.pSetLayouts = layouts;
    if (r == VK_SUCCESS)
        r = vkAllocateDescriptorSets(device, &ai, g_ag_set);
    if (module != VK_NULL_HANDLE)
        vkDestroyShaderModule(device, module, nullptr);
    g_ag_ready = r == VK_SUCCESS;
    flog(AG_LOG, "ghostfix: the any-game ghost fix %s (%d)\n", g_ag_ready ? "ready" : "UNAVAILABLE", (int)r);
}

/* after LSFG's passes for block seq: its generated frames (gens of them, output set target) checked against the two
 * real frames they lie between */
static void anyguard_record(VkCommandBuffer cmd, uint32_t gens, uint32_t target, bool generated)
{
    if (!any_game() || !g_backend)
        return;
    const bool view = sw_on(any_sw("ghostfix-view")); /* a picture of the test in the generated frames (anyguard.comp) */
    const bool on = (sw_on(any_sw("ghostfix")) || view) && !g_any_safe, dbg = sw_on(any_sw("ghostfix-debug")); /* not in a safe start */
    if (on != g_ag_was_on || (dbg || view) != g_ag_was_dbg || !g_ag_on_logged)
    {
        g_ag_was_on = on, g_ag_was_dbg = dbg || view, g_ag_on_logged = true;
        flog(AG_LOG, "live: ghost fix %s%s (%s)\n", on ? "ON" : "off",
             on && view ? ", the test's picture ON (ghostfix-view)" : on && dbg ? ", debug tint ON" : "", any_sw("ghostfix"));
    }
    if (!on || !generated || gens == 0 || gens > 2 || g_backend->Count() < 2)
        return;
    if (!g_ag_tried)
        ag_init(g_vkdevice);
    if (!g_ag_ready)
        return;
    const uint64_t c = g_backend->Count() - 1; /* the frame Record just took: the newer real frame */
    const VkImageView prev = g_backend->FrameView(c - 1), next = g_backend->FrameView(c);
    if (prev == VK_NULL_HANDLE || next == VK_NULL_HANDLE)
        return;
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0,
                         nullptr, 0, nullptr);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_ag_pipe);
    for (uint32_t g = 0; g < gens; g++)
    {
        const VkImageView out = g_backend->OutputView(g, target);
        if (out == VK_NULL_HANDLE)
            continue;
        VkDescriptorImageInfo ii[4] = {{VK_NULL_HANDLE, prev, VK_IMAGE_LAYOUT_GENERAL},
                                       {VK_NULL_HANDLE, next, VK_IMAGE_LAYOUT_GENERAL},
                                       {VK_NULL_HANDLE, out, VK_IMAGE_LAYOUT_GENERAL},
                                       {VK_NULL_HANDLE, out, VK_IMAGE_LAYOUT_GENERAL}};
        VkWriteDescriptorSet w[4] = {};
        for (uint32_t i = 0; i < 4; i++)
        {
            w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w[i].dstSet = g_ag_set[g];
            w[i].dstBinding = i;
            w[i].descriptorCount = 1;
            w[i].descriptorType = i == 3 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
            w[i].pImageInfo = &ii[i];
        }
        vkUpdateDescriptorSets(g_ag_device, 4, w, 0, nullptr);
        /* still: the real frames within ~3 % of each other; bad: the generated pixel ~10 % off them (PQ / sRGB values) */
        /* move / fade: real frames ~8 % apart, the generated pixel within a quarter of that of their mix (anyguard.comp) */
        const ag_push pc = {LSFG_W, LSFG_H, gens == 2 ? (g ? 2.0f / 3.0f : 1.0f / 3.0f) : 0.5f, 0.03f, 0.10f,
                            view ? 2u : dbg ? 1u : 0u, 0.08f, 0.25f};
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_ag_playout, 0, 1, &g_ag_set[g], 0, nullptr);
        vkCmdPushConstants(cmd, g_ag_playout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        vkCmdDispatch(cmd, (LSFG_W + 7u) / 8u, (LSFG_H + 7u) / 8u, 1);
        g_ag_passes++;
    }
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT |
                       VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT |
                             VK_PIPELINE_STAGE_HOST_BIT,
                         0, 1, &mb, 0, nullptr, 0, nullptr);
    g_ag_blocks++;
}
