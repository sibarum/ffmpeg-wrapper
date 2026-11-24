/*
 * gpu.c — decoding on the GPU, through FFmpeg's Vulkan Video hwaccels, into images another process imports.
 *
 * A video opened with ffw_open_gpu decodes H.264, HEVC, AV1 or VP9 on the GPU the caller names by its device and
 * driver UUIDs, the GPU its own process draws with. Each frame is a VkImage of FFmpeg's pool, made exportable
 * (patches/vulkan-decode-export.patch), and a timeline semaphore its decode signals. The caller keeps a frame
 * (ffw_keep), learns which image it is and the value to wait for, and, the first time it meets an image, everything
 * needed to import it on its own device: the image's creation parameters, its memory and semaphore as OS handles
 * (ffw_gpu_describe). Nothing is copied, on the CPU or on the GPU: the importer samples the very image decoded into.
 *
 * What the importer may do with an image while it keeps the frame: wait for the value and sample it, in
 * VK_IMAGE_LAYOUT_GENERAL, the layout it is in, and nothing else. A GPU's decoder may decode into its DPB, so a frame
 * handed out is a reference picture it goes on reading (NVIDIA's only mode); a layout changed under it, by a process
 * that cannot share FFmpeg's AVVkFrame state, would be a fault. So the device keeps every picture in GENERAL, with
 * VK_KHR_unified_image_layouts for video, and a GPU without it decodes nothing here (patches/vulkan-decode-export.patch
 * makes FFmpeg do so). The decoder writes an image only once it is back in the pool, which is once every frame kept from
 * it is released and nothing refers to it as a reference; the importer has finished reading it by then.
 *
 * Everything else about a video is ffwrap.c's; only what needs Vulkan's or FFmpeg's hardware structs is here.
 */
#include "ffwrap.h"
#include "internal.h"

#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#define VK_USE_PLATFORM_WIN32_KHR
#else
#include <dlfcn.h>
#include <unistd.h>
#endif

#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_vulkan.h>
#include <libavutil/pixdesc.h>

#include <vulkan/vulkan.h>
#ifdef _WIN32
#include <vulkan/vulkan_win32.h>
#endif

#define UUID_BYTES 16

/* Images met so far, by their AVVkFrame, each given an id the first time. Ids rise for the video's life and are never
 * reused, so an importer never mistakes a new image for one it imported. */
typedef struct Known {
    const AVVkFrame *frame;
    int32_t id;
    int exported;           /* its handles made, held until the video closes */
    int64_t memory;         /* a HANDLE on Windows, a file descriptor elsewhere */
    int64_t semaphore;
} Known;

struct FfwGpu {
    AVBufferRef *device;
    AVBufferRef *frames;          /* the pool images come from, held: when it changes, every image met before is gone */
    Known *known;
    int count, capacity;
    int32_t next_id;
    int32_t oldest;               /* ids below it are of a pool no longer used */
    char refused[256];            /* why the decoder would not take the stream on the GPU, if it would not */
};

/* --- finding the GPU by its UUIDs, before FFmpeg makes a device on it ----------------------------------------- */

/* The physical device's index in the loader's order whose device and driver UUIDs are `uuids` (32 bytes), or -1 with
 * the reason said. A throwaway instance with nothing enabled, so asking costs milliseconds; FFmpeg's own instance lists
 * the same devices in the same order, which ffwi_gpu_new checks after. */
static int find_device(const uint8_t *uuids) {
#ifdef _WIN32
    HMODULE lib = LoadLibraryA("vulkan-1.dll");
    PFN_vkGetInstanceProcAddr gipa = lib ? (PFN_vkGetInstanceProcAddr) (void *) GetProcAddress(lib, "vkGetInstanceProcAddr") : NULL;
#else
    void *lib = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    PFN_vkGetInstanceProcAddr gipa = lib ? (PFN_vkGetInstanceProcAddr) dlsym(lib, "vkGetInstanceProcAddr") : NULL;
#endif
    if (gipa == NULL) {
        ffwi_fail("no Vulkan loader on this machine");
        return -1;
    }
    PFN_vkCreateInstance create = (PFN_vkCreateInstance) gipa(NULL, "vkCreateInstance");
    VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_1};
    VkInstanceCreateInfo info = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    VkInstance inst = VK_NULL_HANDLE;
    int found = -1;
    if (create == NULL || create(&info, NULL, &inst) != VK_SUCCESS) {
        ffwi_fail("Vulkan would not make an instance");
    } else {
        PFN_vkEnumeratePhysicalDevices enumerate =
                (PFN_vkEnumeratePhysicalDevices) gipa(inst, "vkEnumeratePhysicalDevices");
        PFN_vkGetPhysicalDeviceProperties2 props2 =
                (PFN_vkGetPhysicalDeviceProperties2) gipa(inst, "vkGetPhysicalDeviceProperties2");
        PFN_vkDestroyInstance destroy = (PFN_vkDestroyInstance) gipa(inst, "vkDestroyInstance");
        VkPhysicalDevice devices[16];
        uint32_t n = 16;
        if (enumerate(inst, &n, devices) < 0) {
            n = 0;
        }
        for (uint32_t i = 0; i < n && found < 0; i++) {
            VkPhysicalDeviceIDProperties id = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
            VkPhysicalDeviceProperties2 p = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &id};
            props2(devices[i], &p);
            if (memcmp(id.deviceUUID, uuids, UUID_BYTES) == 0 && memcmp(id.driverUUID, uuids + UUID_BYTES, UUID_BYTES) == 0) {
                found = (int) i;
            }
        }
        if (found < 0) {
            ffwi_fail("no GPU here has the device and driver the application draws with (%u looked at)", n);
        }
        destroy(inst, NULL);
    }
#ifdef _WIN32
    FreeLibrary(lib);
#else
    dlclose(lib);
#endif
    return found;
}

static int has_extension(const AVVulkanDeviceContext *d, const char *name) {
    for (int i = 0; i < d->nb_enabled_dev_extensions; i++) {
        if (strcmp(d->enabled_dev_extensions[i], name) == 0) {
            return 1;
        }
    }
    return 0;
}

#ifdef _WIN32
#define MEMORY_EXTENSION VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME
#define SEMAPHORE_EXTENSION VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME
#define MEMORY_HANDLE VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT
#define SEMAPHORE_HANDLE VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT
#else
#define MEMORY_EXTENSION VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME
#define SEMAPHORE_EXTENSION VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME
#define MEMORY_HANDLE VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT
#define SEMAPHORE_HANDLE VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT
#endif

FfwGpu *ffwi_gpu_new(const uint8_t *uuids) {
    if (uuids == NULL) {
        ffwi_fail("no GPU named to decode on");
        return NULL;
    }
    int index = find_device(uuids);
    if (index < 0) {
        return NULL;
    }
    char which[16];
    snprintf(which, sizeof which, "%d", index);
    AVBufferRef *device = NULL;
    int code = av_hwdevice_ctx_create(&device, AV_HWDEVICE_TYPE_VULKAN, which, NULL, 0);
    if (code < 0) {
        ffwi_fail_av("Vulkan would not make a device on the GPU", code);
        return NULL;
    }
    AVVulkanDeviceContext *d = ((AVHWDeviceContext *) device->data)->hwctx;

    /* The same GPU as the application's, in FFmpeg's instance too. */
    PFN_vkGetPhysicalDeviceProperties2 props2 =
            (PFN_vkGetPhysicalDeviceProperties2) d->get_proc_addr(d->inst, "vkGetPhysicalDeviceProperties2");
    VkPhysicalDeviceIDProperties id = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
    VkPhysicalDeviceProperties2 p = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &id};
    props2(d->phys_dev, &p);
    if (memcmp(id.deviceUUID, uuids, UUID_BYTES) != 0 || memcmp(id.driverUUID, uuids + UUID_BYTES, UUID_BYTES) != 0) {
        ffwi_fail("FFmpeg's Vulkan listed the GPUs in another order: device %d is not the application's", index);
        av_buffer_unref(&device);
        return NULL;
    }
    int decodes = 0;
    for (int i = 0; i < d->nb_qf; i++) {
        decodes |= (d->qf[i].flags & VK_QUEUE_VIDEO_DECODE_BIT_KHR) != 0;
    }
    if (!decodes) {
        ffwi_fail("%s has no video decode queue", p.properties.deviceName);
        av_buffer_unref(&device);
        return NULL;
    }
    if (!has_extension(d, MEMORY_EXTENSION) || !has_extension(d, SEMAPHORE_EXTENSION)) {
        ffwi_fail("%s cannot share its images with another process (%s, %s)", p.properties.deviceName,
                  MEMORY_EXTENSION, SEMAPHORE_EXTENSION);
        av_buffer_unref(&device);
        return NULL;
    }
    /* Pictures in GENERAL throughout, or another process could not sample one the decoder still reads (see above). */
    const VkPhysicalDeviceUnifiedImageLayoutsFeaturesKHR *unified = NULL;
    for (const VkBaseInStructure *s = d->device_features.pNext; s != NULL; s = s->pNext) {
        if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_UNIFIED_IMAGE_LAYOUTS_FEATURES_KHR) {
            unified = (const VkPhysicalDeviceUnifiedImageLayoutsFeaturesKHR *) s;
        }
    }
    if (!has_extension(d, VK_KHR_UNIFIED_IMAGE_LAYOUTS_EXTENSION_NAME) || unified == NULL
            || !unified->unifiedImageLayoutsVideo) {
        ffwi_fail("%s cannot keep decoded pictures in a layout another process may sample them in "
                  "(VK_KHR_unified_image_layouts, unifiedImageLayoutsVideo)", p.properties.deviceName);
        av_buffer_unref(&device);
        return NULL;
    }
    FfwGpu *g = av_mallocz(sizeof *g);
    if (g == NULL) {
        ffwi_fail("out of memory");
        av_buffer_unref(&device);
        return NULL;
    }
    g->device = device;
    return g;
}

/* --- the decoder on it ---------------------------------------------------------------------------------------- */

/* Vulkan, or nothing: a decoder that cannot decode the stream on the GPU fails rather than quietly decoding it on
 * the CPU into memory nobody lent it. The caller then decodes it on the CPU itself, knowing why. */
static enum AVPixelFormat vulkan_only(AVCodecContext *c, const enum AVPixelFormat *offered) {
    FfwGpu *g = c->opaque;
    for (const enum AVPixelFormat *f = offered; *f != AV_PIX_FMT_NONE; f++) {
        if (*f == AV_PIX_FMT_VULKAN) {
            return *f;
        }
    }
    const char *profile = avcodec_profile_name(c->codec_id, c->profile);
    snprintf(g->refused, sizeof g->refused, "the GPU's decoder does not take %s%s%s, %s",
             avcodec_get_name(c->codec_id), profile ? " " : "", profile ? profile : "",
             av_get_pix_fmt_name(c->sw_pix_fmt));
    return AV_PIX_FMT_NONE;
}

const AVCodec *ffwi_gpu_decoder(int id) {
    switch ((enum AVCodecID) id) {
        case AV_CODEC_ID_H264: return avcodec_find_decoder_by_name("h264");
        case AV_CODEC_ID_HEVC: return avcodec_find_decoder_by_name("hevc");
        case AV_CODEC_ID_VP9: return avcodec_find_decoder_by_name("vp9");
        /* FFmpeg's own, which decodes only through a hwaccel; dav1d is the CPU's */
        case AV_CODEC_ID_AV1: return avcodec_find_decoder_by_name("av1");
        default: return NULL;
    }
}

int ffwi_gpu_setup(FfwGpu *g, AVCodecContext *c) {
    c->hw_device_ctx = av_buffer_ref(g->device);
    if (c->hw_device_ctx == NULL) {
        ffwi_fail("out of memory");
        return 0;
    }
    c->opaque = g;
    c->get_format = vulkan_only;
    /* One thread: the hwaccel submits each frame's decode itself, and frame threads would only hold more of them. */
    c->thread_count = 1;
    return 1;
}

const char *ffwi_gpu_refused(const FfwGpu *g) {
    return g->refused[0] ? g->refused : NULL;
}

void ffwi_gpu_free(FfwGpu *g) {
    if (g == NULL) {
        return;
    }
    for (int i = 0; i < g->count; i++) {
        if (g->known[i].exported) {
#ifdef _WIN32
            CloseHandle((HANDLE) (intptr_t) g->known[i].memory);
            CloseHandle((HANDLE) (intptr_t) g->known[i].semaphore);
#else
            close((int) g->known[i].memory);
            close((int) g->known[i].semaphore);
#endif
        }
    }
    av_free(g->known);
    av_buffer_unref(&g->frames);
    av_buffer_unref(&g->device);
    av_free(g);
}

/* --- images, by id -------------------------------------------------------------------------------------------- */

/* The id of the image `f` is in, given now if it is new. When its pool is not the one before (the decoder made a new
 * one, at a change of size), every image met before is forgotten and its handles closed: none will be decoded into
 * again, and the importer learns so from ffw_gpu_oldest. */
static Known *image_of(FfwGpu *g, const AVFrame *f) {
    const AVVkFrame *vkf = (const AVVkFrame *) f->data[0];
    if (f->hw_frames_ctx == NULL || vkf == NULL) {
        return NULL;
    }
    if (g->frames == NULL || g->frames->data != f->hw_frames_ctx->data) {
        for (int i = 0; i < g->count; i++) {
            if (g->known[i].exported) {
#ifdef _WIN32
                CloseHandle((HANDLE) (intptr_t) g->known[i].memory);
                CloseHandle((HANDLE) (intptr_t) g->known[i].semaphore);
#else
                close((int) g->known[i].memory);
                close((int) g->known[i].semaphore);
#endif
            }
        }
        g->count = 0;
        g->oldest = g->next_id;
        av_buffer_unref(&g->frames);
        g->frames = av_buffer_ref(f->hw_frames_ctx);
        if (g->frames == NULL) {
            ffwi_fail("out of memory");
            return NULL;
        }
    }
    for (int i = 0; i < g->count; i++) {
        if (g->known[i].frame == vkf) {
            return &g->known[i];
        }
    }
    if (g->count == g->capacity) {
        int capacity = g->capacity ? g->capacity * 2 : 16;
        Known *more = av_realloc_array(g->known, capacity, sizeof *more);
        if (more == NULL) {
            ffwi_fail("out of memory");
            return NULL;
        }
        g->known = more;
        g->capacity = capacity;
    }
    Known *k = &g->known[g->count++];
    memset(k, 0, sizeof *k);
    k->frame = vkf;
    k->id = g->next_id++;
    return k;
}

static Known *by_id(FfwGpu *g, int32_t id) {
    for (int i = 0; i < g->count; i++) {
        if (g->known[i].id == id) {
            return &g->known[i];
        }
    }
    return NULL;
}

/* What a kept GPU frame carries, in its opaque_ref (which every reference to it shares): its image's id, and the
 * layout and semaphore value its decode left, as they were when it was kept. */
typedef struct KeptImage {
    int32_t id;
    int32_t layout;
    int64_t value;
} KeptImage;

static const KeptImage *kept_image(const AVFrame *kept) {
    if (kept == NULL || kept->format != AV_PIX_FMT_VULKAN || kept->opaque_ref == NULL
            || kept->opaque_ref->size != sizeof(KeptImage)) {
        return NULL;
    }
    return (const KeptImage *) kept->opaque_ref->data;
}

/* A reference to the held frame, for another process to sample its image: its layout (GENERAL) and the value its
 * decode signals, noted for the importer as they are now. The value goes on rising afterwards, each time a later decode
 * reads the picture as a reference; a wait for the noted one is met by the first. Nothing of FFmpeg's state is touched:
 * the importer changes nothing of the image, so the decoder goes on with it as it was. */
AVFrame *ffwi_gpu_keep(FfwGpu *g, const AVFrame *f) {
    if (f->format != AV_PIX_FMT_VULKAN) {
        ffwi_fail("the frame held was not decoded on the GPU");
        return NULL;
    }
    Known *k = image_of(g, f);
    if (k == NULL) {
        return NULL;
    }
    AVBufferRef *note = av_buffer_allocz(sizeof(KeptImage));
    AVFrame *kept = note != NULL ? av_frame_clone(f) : NULL;
    if (kept == NULL) {
        av_buffer_unref(&note);
        ffwi_fail("out of memory for a frame");
        return NULL;
    }
    KeptImage *info = (KeptImage *) note->data;
    info->id = k->id;
    AVHWFramesContext *hwfc = (AVHWFramesContext *) f->hw_frames_ctx->data;
    AVVulkanFramesContext *fc = hwfc->hwctx;
    AVVkFrame *vkf = (AVVkFrame *) f->data[0];
    fc->lock_frame(hwfc, vkf);
    info->layout = (int32_t) vkf->layout[0];
    info->value = (int64_t) vkf->sem_value[0];
    fc->unlock_frame(hwfc, vkf);
    av_buffer_unref(&kept->opaque_ref);
    kept->opaque_ref = note;
    return kept;
}

int32_t ffwi_gpu_oldest(const FfwGpu *g) {
    return g->oldest;
}

/* --- describing an image to its importer ---------------------------------------------------------------------- */

static const VkBaseInStructure *find_struct(const void *chain, VkStructureType type) {
    for (const VkBaseInStructure *s = chain; s != NULL; s = s->pNext) {
        if (s->sType == type) {
            return s;
        }
    }
    return NULL;
}

/* The memory type FFmpeg allocated the image from: the first device-local one its requirements allow that its heap
 * can hold (hwcontext_vulkan.c's alloc_mem), which an import must name again. */
static int memory_type(const AVVulkanDeviceContext *d, uint32_t bits, VkDeviceSize size) {
    PFN_vkGetPhysicalDeviceMemoryProperties props =
            (PFN_vkGetPhysicalDeviceMemoryProperties) d->get_proc_addr(d->inst, "vkGetPhysicalDeviceMemoryProperties");
    VkPhysicalDeviceMemoryProperties m;
    props(d->phys_dev, &m);
    for (uint32_t i = 0; i < m.memoryTypeCount; i++) {
        if ((bits & (1u << i)) && (m.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)
                && size <= m.memoryHeaps[m.memoryTypes[i].heapIndex].size) {
            return (int) i;
        }
    }
    return -1;
}

static int export_handles(const AVVulkanDeviceContext *d, const AVVkFrame *vkf, Known *k) {
    PFN_vkGetDeviceProcAddr gdpa = (PFN_vkGetDeviceProcAddr) d->get_proc_addr(d->inst, "vkGetDeviceProcAddr");
#ifdef _WIN32
    PFN_vkGetMemoryWin32HandleKHR memory =
            (PFN_vkGetMemoryWin32HandleKHR) gdpa(d->act_dev, "vkGetMemoryWin32HandleKHR");
    PFN_vkGetSemaphoreWin32HandleKHR semaphore =
            (PFN_vkGetSemaphoreWin32HandleKHR) gdpa(d->act_dev, "vkGetSemaphoreWin32HandleKHR");
    VkMemoryGetWin32HandleInfoKHR mi = {.sType = VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR,
                                        .memory = vkf->mem[0], .handleType = MEMORY_HANDLE};
    VkSemaphoreGetWin32HandleInfoKHR si = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_GET_WIN32_HANDLE_INFO_KHR,
                                           .semaphore = vkf->sem[0], .handleType = SEMAPHORE_HANDLE};
    HANDLE hm = NULL;
    HANDLE hs = NULL;
    if (memory == NULL || semaphore == NULL || memory(d->act_dev, &mi, &hm) != VK_SUCCESS) {
        ffwi_fail("the decoder's image would not be exported");
        return 0;
    }
    if (semaphore(d->act_dev, &si, &hs) != VK_SUCCESS) {
        CloseHandle(hm);
        ffwi_fail("the decoder's image's semaphore would not be exported");
        return 0;
    }
    k->memory = (int64_t) (intptr_t) hm;
    k->semaphore = (int64_t) (intptr_t) hs;
#else
    PFN_vkGetMemoryFdKHR memory = (PFN_vkGetMemoryFdKHR) gdpa(d->act_dev, "vkGetMemoryFdKHR");
    PFN_vkGetSemaphoreFdKHR semaphore = (PFN_vkGetSemaphoreFdKHR) gdpa(d->act_dev, "vkGetSemaphoreFdKHR");
    VkMemoryGetFdInfoKHR mi = {.sType = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR,
                               .memory = vkf->mem[0], .handleType = MEMORY_HANDLE};
    VkSemaphoreGetFdInfoKHR si = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR,
                                  .semaphore = vkf->sem[0], .handleType = SEMAPHORE_HANDLE};
    int fm = -1;
    int fs = -1;
    if (memory == NULL || semaphore == NULL || memory(d->act_dev, &mi, &fm) != VK_SUCCESS) {
        ffwi_fail("the decoder's image would not be exported");
        return 0;
    }
    if (semaphore(d->act_dev, &si, &fs) != VK_SUCCESS) {
        close(fm);
        ffwi_fail("the decoder's image's semaphore would not be exported");
        return 0;
    }
    k->memory = fm;
    k->semaphore = fs;
#endif
    k->exported = 1;
    return 1;
}

int32_t ffwi_gpu_describe(FfwGpu *g, const AVFrame *kept, int64_t *out, int32_t n) {
    const KeptImage *note = kept_image(kept);
    if (note == NULL || n < FFW_GPU_FIELDS) {
        ffwi_fail("not a GPU frame kept from this video, or room for fewer than %d fields", FFW_GPU_FIELDS);
        return 0;
    }
    Known *k = by_id(g, note->id);
    if (k == NULL) {
        ffwi_fail("the frame's image is of a pool no longer used");
        return 0;
    }
    const AVVkFrame *vkf = (const AVVkFrame *) kept->data[0];
    AVHWFramesContext *hwfc = (AVHWFramesContext *) kept->hw_frames_ctx->data;
    const AVVulkanFramesContext *fc = hwfc->hwctx;
    const AVVulkanDeviceContext *d = hwfc->device_ctx->hwctx;
    if (vkf->img[1] != VK_NULL_HANDLE) {
        ffwi_fail("the decoder's frame is in more than one image");
        return 0;
    }
    if (!k->exported && !export_handles(d, vkf, k)) {
        return 0;
    }
    PFN_vkGetDeviceProcAddr gdpa = (PFN_vkGetDeviceProcAddr) d->get_proc_addr(d->inst, "vkGetDeviceProcAddr");
    PFN_vkGetImageMemoryRequirements2 reqs =
            (PFN_vkGetImageMemoryRequirements2) gdpa(d->act_dev, "vkGetImageMemoryRequirements2");
    VkMemoryDedicatedRequirements dedicated = {.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS};
    VkMemoryRequirements2 req = {.sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2, .pNext = &dedicated};
    VkImageMemoryRequirementsInfo2 ri = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2,
                                         .image = vkf->img[0]};
    reqs(d->act_dev, &ri, &req);

    const VkVideoProfileListInfoKHR *list = (const VkVideoProfileListInfoKHR *)
            find_struct(fc->create_pnext, VK_STRUCTURE_TYPE_VIDEO_PROFILE_LIST_INFO_KHR);
    if (list == NULL || list->profileCount != 1) {
        ffwi_fail("the decoder's images name %u video profiles, not one", list ? list->profileCount : 0);
        return 0;
    }
    const VkVideoProfileInfoKHR *profile = &list->pProfiles[0];
    const VkVideoDecodeUsageInfoKHR *usage = (const VkVideoDecodeUsageInfoKHR *)
            find_struct(profile->pNext, VK_STRUCTURE_TYPE_VIDEO_DECODE_USAGE_INFO_KHR);

    for (int i = 0; i < n; i++) {
        out[i] = 0;
    }
    out[FFW_GPU_FORMAT] = fc->format[0];
    out[FFW_GPU_WIDTH] = hwfc->width;
    out[FFW_GPU_HEIGHT] = hwfc->height;
    out[FFW_GPU_FLAGS] = fc->img_flags;
    out[FFW_GPU_USAGE] = fc->usage;
    out[FFW_GPU_TILING] = fc->tiling;
    out[FFW_GPU_LAYERS] = fc->nb_layers ? fc->nb_layers : 1;
    /* The queue families the image is shared among: FFmpeg's, each once, in its order (hwcontext_vulkan.c). */
    int families = 0;
    for (int i = 0; i < d->nb_qf; i++) {
        int seen = 0;
        for (int j = 0; j < i; j++) {
            seen |= d->qf[j].idx == d->qf[i].idx;
        }
        if (!seen) {
            if (families == FFW_GPU_MAX_FAMILIES) {
                ffwi_fail("the decoder's images are shared among more than %d queue families", FFW_GPU_MAX_FAMILIES);
                return 0;
            }
            out[FFW_GPU_FAMILY0 + families++] = d->qf[i].idx;
        }
    }
    out[FFW_GPU_FAMILIES] = families;
    out[FFW_GPU_MEMORY_SIZE] = (int64_t) req.memoryRequirements.size;
    out[FFW_GPU_MEMORY_TYPE] = memory_type(d, req.memoryRequirements.memoryTypeBits, req.memoryRequirements.size);
    out[FFW_GPU_DEDICATED] = dedicated.prefersDedicatedAllocation || dedicated.requiresDedicatedAllocation;
    out[FFW_GPU_MEMORY_HANDLE] = k->memory;
    out[FFW_GPU_SEMAPHORE_HANDLE] = k->semaphore;
    out[FFW_GPU_MEMORY_HANDLE_TYPE] = MEMORY_HANDLE;
    out[FFW_GPU_SEMAPHORE_HANDLE_TYPE] = SEMAPHORE_HANDLE;
    out[FFW_GPU_CODEC_OPERATION] = profile->videoCodecOperation;
    out[FFW_GPU_CHROMA] = profile->chromaSubsampling;
    out[FFW_GPU_LUMA_DEPTH] = profile->lumaBitDepth;
    out[FFW_GPU_CHROMA_DEPTH] = profile->chromaBitDepth;
    out[FFW_GPU_USAGE_HINTS] = usage ? (int64_t) usage->videoUsageHints : -1;
    switch (profile->videoCodecOperation) {
        case VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR: {
            const VkVideoDecodeH264ProfileInfoKHR *h = (const VkVideoDecodeH264ProfileInfoKHR *)
                    find_struct(profile->pNext, VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_PROFILE_INFO_KHR);
            out[FFW_GPU_CODEC_PROFILE] = h ? h->stdProfileIdc : -1;
            out[FFW_GPU_CODEC_DETAIL] = h ? (int64_t) h->pictureLayout : -1;
            break;
        }
        case VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR: {
            const VkVideoDecodeH265ProfileInfoKHR *h = (const VkVideoDecodeH265ProfileInfoKHR *)
                    find_struct(profile->pNext, VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_PROFILE_INFO_KHR);
            out[FFW_GPU_CODEC_PROFILE] = h ? h->stdProfileIdc : -1;
            break;
        }
        case VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR: {
            const VkVideoDecodeAV1ProfileInfoKHR *a = (const VkVideoDecodeAV1ProfileInfoKHR *)
                    find_struct(profile->pNext, VK_STRUCTURE_TYPE_VIDEO_DECODE_AV1_PROFILE_INFO_KHR);
            out[FFW_GPU_CODEC_PROFILE] = a ? a->stdProfile : -1;
            out[FFW_GPU_CODEC_DETAIL] = a ? a->filmGrainSupport : -1;
            break;
        }
        case VK_VIDEO_CODEC_OPERATION_DECODE_VP9_BIT_KHR: {
            const VkVideoDecodeVP9ProfileInfoKHR *v = (const VkVideoDecodeVP9ProfileInfoKHR *)
                    find_struct(profile->pNext, VK_STRUCTURE_TYPE_VIDEO_DECODE_VP9_PROFILE_INFO_KHR);
            out[FFW_GPU_CODEC_PROFILE] = v ? v->stdProfile : -1;
            break;
        }
        default:
            ffwi_fail("a video profile for codec operation %d, which is none of the four", profile->videoCodecOperation);
            return 0;
    }
    if (out[FFW_GPU_MEMORY_TYPE] < 0) {
        ffwi_fail("no device-local memory type fits the decoder's image");
        return 0;
    }
    return FFW_GPU_FIELDS;
}

int32_t ffwi_gpu_image(const AVFrame *kept) {
    const KeptImage *note = kept_image(kept);
    return note != NULL ? note->id : -1;
}

int64_t ffwi_gpu_value(const AVFrame *kept) {
    const KeptImage *note = kept_image(kept);
    return note != NULL ? note->value : -1;
}

int32_t ffwi_gpu_layout(const AVFrame *kept) {
    const KeptImage *note = kept_image(kept);
    return note != NULL ? note->layout : -1;
}
