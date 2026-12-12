#include "vka_zerofg.h"

#include <cstdio>
#include <memory>
#include "zerofg/zerofg.h"

namespace {
std::unique_ptr<zerofg::Interpolator> g_zfg;

static zerofg::Image wrap_img(const vka_zfg_img_t *im) {
    zerofg::Image z;
    z.image = im->image;
    z.view = im->view;
    z.layout = im->layout;
    z.format = im->format;
    z.width = im->width;
    z.height = im->height;
    z.usage = im->usage;
    z.tiling = VK_IMAGE_TILING_OPTIMAL;
    z.view_type = VK_IMAGE_VIEW_TYPE_2D;
    z.creation_facts_known = true;
    z.sequence = im->sequence;
    return z;
}

static const char *status_str(zerofg::Status s) {
    switch (s) {
    case zerofg::Status::kSuccess: return "ok";
    case zerofg::Status::kInvalidArgument: return "invalid_argument";
    case zerofg::Status::kUnsupported: return "unsupported";
    case zerofg::Status::kOutOfMemory: return "out_of_memory";
    case zerofg::Status::kVulkanError: return "vulkan_error";
    }
    return "unknown";
}
} // namespace

extern "C" int vka_zfg_create(const vka_zfg_init_t *in, char *err, size_t err_len) {
    g_zfg.reset();
    if (!in || !in->inst || !in->pd || !in->dev || !in->gipa) {
        if (err && err_len) snprintf(err, err_len, "invalid Vulkan handles");
        return 0;
    }
    if (in->api_version < VK_API_VERSION_1_3) {
        if (err && err_len) snprintf(err, err_len, "Vulkan API < 1.3");
        return 0;
    }
    if (!in->sync2) {
        if (err && err_len) snprintf(err, err_len, "missing synchronization2");
        return 0;
    }
    if (!in->ext_img_fmt) {
        if (err && err_len) snprintf(err, err_len, "missing shaderStorageImageExtendedFormats");
        return 0;
    }

    zerofg::CreateInfo ci;
    ci.vulkan.instance = in->inst;
    ci.vulkan.physical_device = in->pd;
    ci.vulkan.device = in->dev;
    ci.vulkan.get_instance_proc_addr = in->gipa;
    ci.mode = (in->mode == 0) ? zerofg::Mode::kReallyZero : zerofg::Mode::kZero;
    ci.backend = (in->backend == 1) ? zerofg::Backend::kCompat : zerofg::Backend::kAuto;
    ci.frame_context_count = 6;
    ci.zero_options = (in->mode == 1) ? zerofg::kZeroLight : 0u;

    ci.capabilities.effective_api_version = in->api_version;
    ci.capabilities.synchronization2_enabled = in->sync2 != 0;
    ci.capabilities.shader_storage_image_extended_formats_enabled = in->ext_img_fmt != 0;
    ci.capabilities.shader_float16_supported = in->fp16 != 0;
    ci.capabilities.shader_float16_enabled = in->fp16 != 0;
    ci.capabilities.subgroup_size = in->subgroup_size;
    ci.capabilities.subgroup_min_size = in->subgroup_min;
    ci.capabilities.subgroup_max_size = in->subgroup_max;
    ci.capabilities.subgroup_supported_stages = in->subgroup_stages;
    ci.capabilities.subgroup_supported_operations = in->subgroup_ops;
    ci.capabilities.maintenance4_supported = in->maint4 != 0;
    ci.capabilities.maintenance4_enabled = in->maint4 != 0;

    zerofg::Status st = zerofg::Status::kSuccess;
    g_zfg = zerofg::Interpolator::Create(ci, &st);
    if (!g_zfg && ci.backend != zerofg::Backend::kCompat) {
        ci.backend = zerofg::Backend::kCompat;
        g_zfg = zerofg::Interpolator::Create(ci, &st);
    }
    if (!g_zfg) {
        if (err && err_len) snprintf(err, err_len, "ZeroFG::Create failed (%s)", status_str(st));
        return 0;
    }
    return 1;
}

extern "C" int vka_zfg_resize(uint32_t w, uint32_t h, VkFormat in_fmt, VkFormat out_fmt, char *err, size_t err_len) {
    if (!g_zfg) {
        if (err && err_len) snprintf(err, err_len, "ZeroFG not created");
        return 0;
    }
    zerofg::Status st = g_zfg->Resize(w, h, in_fmt, out_fmt);
    if (st != zerofg::Status::kSuccess) {
        if (err && err_len) snprintf(err, err_len, "ZeroFG::Resize(%ux%u) failed (%s)", w, h, status_str(st));
        return 0;
    }
    return 1;
}

extern "C" int vka_zfg_interpolate(VkCommandBuffer cb, uint32_t ctx_idx,
                                   const vka_zfg_img_t *prev, const vka_zfg_img_t *curr,
                                   float phase, const vka_zfg_img_t *out) {
    if (!g_zfg || !prev || !curr || !out) return 0;
    zerofg::Image zp = wrap_img(prev);
    zerofg::Image zc = wrap_img(curr);
    zerofg::Image zo = wrap_img(out);
    return g_zfg->Interpolate(cb, ctx_idx, zp, zc, phase, zo) == zerofg::Status::kSuccess ? 1 : 0;
}

extern "C" void vka_zfg_destroy(void) {
    g_zfg.reset();
}
