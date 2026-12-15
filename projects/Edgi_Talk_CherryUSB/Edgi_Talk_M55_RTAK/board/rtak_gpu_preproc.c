#include <rtthread.h>

#if defined(RTAK_BSP) && defined(RT_AI_LIB)
#include "rt_ai_image.h"

#ifdef BSP_RTAK_GPU_PREPROCESS
#include "drv_vglite.h"
#include "cy_pdl.h"
#include "vg_lite.h"
#include <string.h>

enum {
    CAMERA_WIDTH = 320, CAMERA_HEIGHT = 240,
    INPUT_WIDTH = 192, INPUT_HEIGHT = 192, ACTIVE_HEIGHT = 144,
    PAD_ROWS = (INPUT_HEIGHT - ACTIVE_HEIGHT) / 2,
    PAD_BYTES = PAD_ROWS * INPUT_WIDTH * 3,
    ACTIVE_PIXELS = INPUT_WIDTH * ACTIVE_HEIGHT,
    INPUT_BYTES = INPUT_WIDTH * INPUT_HEIGHT * 3
};
_Static_assert(ACTIVE_PIXELS * 4 == INPUT_BYTES, "RGBA staging must fit the input tensor");
_Static_assert(PAD_BYTES % 4 == 0 && ACTIVE_PIXELS % 4 == 0, "pack four pixels per block");

/* One RGBA8888 pixel is R in bits 7:0, then G, B and A. Load each block
 * completely before overwriting it. The model's RGB byte-minus-128 mapping
 * is the sign-bit flip of the equivalent unsigned pixel byte. */
typedef uint32_t rgba_word __attribute__((may_alias));
static inline void pack_four(const rgba_word *s, rgba_word *d)
{
    uint32_t a = s[0], b = s[1], c = s[2], e = s[3];
    d[0] = ((a & 0xffffffu) | (b << 24)) ^ 0x80808080u;
    d[1] = (((b >> 8) & 0xffffu) | (c << 16)) ^ 0x80808080u;
    d[2] = (((c >> 16) & 0xffu) | (e << 8)) ^ 0x80808080u;
}

static void pack_letterbox(int8_t *tensor, uint8_t pad)
{
    rgba_word *src = (rgba_word *)(void *)tensor;
    rgba_word *dst = (rgba_word *)(void *)(tensor + PAD_BYTES);
    /* src advances by four bytes per pixel and dst by three. At pixel
     * PAD_BYTES the pointers coincide. Each half can be compacted in place. */
    for (unsigned i = PAD_BYTES / 4; i != 0; --i)
        pack_four(src + (i - 1) * 4, dst + (i - 1) * 3);
    for (unsigned i = PAD_BYTES / 4; i < ACTIVE_PIXELS / 4; ++i)
        pack_four(src + i * 4, dst + i * 3);
    memset(tensor, pad ^ 128U, PAD_BYTES);
    memset(tensor + INPUT_BYTES - PAD_BYTES, pad ^ 128U, PAD_BYTES);
}

/* The format is specialized to the exported model. Reject a different
 * input scale/zero point: the caller can run the normal CPU conversion. */
static int is_signed_rgb_lut(const int8_t (*lut)[256])
{
    for (unsigned c = 0; c < 3; ++c)
        for (unsigned i = 0; i < 256; ++i)
            if (lut[c][i] != (int)i - 128) return 0;
    return 1;
}

static vg_lite_buffer_t surface(void *data, int width, int height, int stride,
                                vg_lite_buffer_format_t format)
{
    vg_lite_buffer_t b = {0};
    b.width = width;
    b.height = height;
    b.stride = stride;
    b.format = format;
    b.tiled = VG_LITE_LINEAR;
    b.image_mode = VG_LITE_NORMAL_IMAGE_MODE;
    b.transparency_mode = VG_LITE_IMAGE_OPAQUE;
    b.memory = data;
    b.address = (uint32_t)(uintptr_t)data;
    return b;
}

/* The GPU and CPU share SoCMEM and board-managed HyperRAM. The NPU model
 * input is allocated in GPU-accessible SoCMEM; TCM stays CPU-private. */
static int in_bank(const void *p, size_t n, uintptr_t start, uintptr_t limit)
{
    uintptr_t addr = (uintptr_t)p;
    return addr >= start && addr < limit && n <= limit - addr;
}

static int range_ok(const void *p, size_t bytes)
{
    return p && bytes <= UINTPTR_MAX - (uintptr_t)p;
}

static int overlaps(const void *p, size_t n, const void *q, size_t m)
{
    uintptr_t a = (uintptr_t)p, b = (uintptr_t)q;
    return a < b + m && b < a + n;
}

static int safe_buffers(const rt_ai_image_t *frame, int8_t *tensor,
                        const uint8_t pad[3], const int8_t lut[3][256], rt_ai_image_map_t *map)
{
    const size_t source_bytes = CAMERA_WIDTH * CAMERA_HEIGHT * 2U;
    if (!in_bank(tensor, INPUT_BYTES, 0x26000000u, 0x26500000u) ||
        !(in_bank(frame->data, source_bytes, 0x26000000u, 0x26500000u) ||
          in_bank(frame->data, source_bytes, 0x64200000u, 0x65000000u)) ||
        !range_ok(pad, 3) || !range_ok(lut, 3 * 256) || (map && !range_ok(map, sizeof(*map))))
        return 0;

    if (overlaps(tensor, INPUT_BYTES, frame, sizeof(*frame)) ||
        overlaps(tensor, INPUT_BYTES, frame->data, source_bytes) ||
        overlaps(tensor, INPUT_BYTES, pad, 3) || overlaps(tensor, INPUT_BYTES, lut, 3 * 256))
        return 0;
    return !map || !(overlaps(map, sizeof(*map), tensor, INPUT_BYTES) ||
                     overlaps(map, sizeof(*map), frame, sizeof(*frame)) ||
                     overlaps(map, sizeof(*map), frame->data, source_bytes) ||
                     overlaps(map, sizeof(*map), pad, 3) || overlaps(map, sizeof(*map), lut, 3 * 256));
}

/* Leave other inputs, tensor layouts and quantization ranges to the normal
 * RT-AK implementation. No software fallback is reported as a GPU result. */
static rt_ai_status_t gpu_preprocess(const rt_ai_image_t *frame, int8_t *tensor, size_t bytes,
                                     uint32_t width, uint32_t height, rt_ai_pixel_format_t order,
                                     rt_ai_tensor_layout_t layout, rt_ai_resize_t mode,
                                     const uint8_t pad_rgb[3], const int8_t (*lut)[256], rt_ai_image_map_t *map)
{
    if (!range_ok(frame, sizeof(*frame)) || frame->format != RT_AI_PIXEL_YUYV ||
        frame->width != CAMERA_WIDTH || frame->height != CAMERA_HEIGHT ||
        (frame->stride && frame->stride != CAMERA_WIDTH * 2) ||
        frame->bytes != CAMERA_WIDTH * CAMERA_HEIGHT * 2 || width != INPUT_WIDTH || height != INPUT_HEIGHT ||
        order != RT_AI_PIXEL_RGB888 || layout != RT_AI_TENSOR_NHWC || mode != RT_AI_RESIZE_LETTERBOX ||
        bytes != INPUT_BYTES || ((uintptr_t)tensor & 63U) || ((uintptr_t)frame->data & 31U) ||
        !safe_buffers(frame, tensor, pad_rgb, lut, map) ||
        pad_rgb[0] != pad_rgb[1] || pad_rgb[0] != pad_rgb[2] || !is_signed_rgb_lut(lut))
        return RT_AI_UNSUPPORTED;

    if (lcd_gpu_acquire() != RT_EOK) return RT_AI_BACKEND_ERROR;
    vg_lite_buffer_t src = surface(frame->data, CAMERA_WIDTH, CAMERA_HEIGHT,
                                   CAMERA_WIDTH * 2, VG_LITE_YUY2);
    /* In memory VG_LITE_RGBA8888 puts R, G, B in the lowest three bytes. */
    vg_lite_buffer_t dst = surface(tensor, INPUT_WIDTH, ACTIVE_HEIGHT,
                                   INPUT_WIDTH * 4, VG_LITE_RGBA8888);
    src.yuv.swizzle = VG_LITE_SWIZZLE_UV;
    src.yuv.yuv2rgb = VG_LITE_YUV601;
    SCB_CleanDCache_by_Addr(frame->data, CAMERA_WIDTH * CAMERA_HEIGHT * 2);
    SCB_CleanInvalidateDCache_by_Addr((void *)tensor, INPUT_BYTES);
    vg_lite_matrix_t matrix;
    vg_lite_error_t status = vg_lite_identity(&matrix);
    if (status == VG_LITE_SUCCESS)
        status = vg_lite_scale((float)INPUT_WIDTH / CAMERA_WIDTH, (float)ACTIVE_HEIGHT / CAMERA_HEIGHT, &matrix);
    if (status == VG_LITE_SUCCESS)
        status = vg_lite_blit(&dst, &src, &matrix, VG_LITE_BLEND_NONE, 0, VG_LITE_FILTER_BI_LINEAR);
    if (status == VG_LITE_SUCCESS) status = vg_lite_finish();
    if (status != VG_LITE_SUCCESS) lcd_gpu_abort();
    __DSB();
    SCB_InvalidateDCache_by_Addr((void *)tensor, INPUT_BYTES);
    lcd_gpu_release();
    if (status != VG_LITE_SUCCESS) return RT_AI_BACKEND_ERROR;

    pack_letterbox(tensor, pad_rgb[0]);
    if (map) {
        map->source_width = CAMERA_WIDTH;
        map->source_height = CAMERA_HEIGHT;
        map->scale_x = (float)INPUT_WIDTH / CAMERA_WIDTH;
        map->scale_y = (float)ACTIVE_HEIGHT / CAMERA_HEIGHT;
        map->offset_x = 0;
        map->offset_y = PAD_ROWS;
    }
    return RT_AI_OK;
}
#endif /* BSP_RTAK_GPU_PREPROCESS */

rt_ai_status_t __real_rt_ai_image_resize_int8_layout(const rt_ai_image_t *frame, int8_t *tensor, size_t bytes,
                                                    uint32_t width, uint32_t height, rt_ai_pixel_format_t order,
                                                    rt_ai_tensor_layout_t layout, rt_ai_resize_t mode,
                                                    const uint8_t pad[3], const int8_t (*lut)[256],
                                                    rt_ai_image_map_t *map);

rt_ai_status_t __wrap_rt_ai_image_resize_int8_layout(const rt_ai_image_t *frame, int8_t *tensor, size_t bytes,
                                                    uint32_t width, uint32_t height, rt_ai_pixel_format_t order,
                                                    rt_ai_tensor_layout_t layout, rt_ai_resize_t mode,
                                                    const uint8_t pad[3], const int8_t (*lut)[256],
                                                    rt_ai_image_map_t *map)
{
#ifdef BSP_RTAK_GPU_PREPROCESS
    static unsigned char announced_gpu, reported_error;
    rt_ai_status_t result = gpu_preprocess(frame, tensor, bytes, width, height, order, layout, mode, pad, lut, map);
    if (result == RT_AI_OK) {
        if (!__atomic_exchange_n(&announced_gpu, 1, __ATOMIC_RELAXED))
            rt_kprintf("[rtak] VG-Lite camera preprocessing active\n");
        return RT_AI_OK;
    }
    if (result == RT_AI_BACKEND_ERROR && !__atomic_exchange_n(&reported_error, 1, __ATOMIC_RELAXED))
        rt_kprintf("[rtak] GPU preprocessing unavailable, using CPU resize\n");
#endif
    return __real_rt_ai_image_resize_int8_layout(frame, tensor, bytes, width, height,
                                                 order, layout, mode, pad, lut, map);
}
#endif /* RTAK_BSP && RT_AI_LIB */
