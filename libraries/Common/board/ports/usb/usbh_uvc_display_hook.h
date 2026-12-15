#ifndef USBH_UVC_DISPLAY_HOOK_H
#define USBH_UVC_DISPLAY_HOOK_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint16_t *framebuffer;
    uint16_t lcd_width;
    uint16_t lcd_height;
    uint16_t src_width;
    uint16_t src_height;
    uint16_t dst_width;
    uint16_t dst_height;
    uint16_t dst_y_offset;
} uvc_display_overlay_info_t;

typedef void (*uvc_display_overlay_cb_t)(const uvc_display_overlay_info_t *info, void *user_ctx);

void uvc_display_set_overlay_callback(uvc_display_overlay_cb_t cb, void *user_ctx);

#define USBH_UVC_HAS_YUYV_CONSUMER 1
/* The camera owns data until the callback returns. A consumer that copies
 * or skips a frame returns nonzero to take over presentation for that frame. */
typedef int (*uvc_yuyv_consumer_t)(const uint8_t *data, uint32_t bytes, uint16_t width, uint16_t height);
void uvc_set_yuyv_consumer(uvc_yuyv_consumer_t consumer);
void uvc_present_yuyv(uint8_t *data, uint16_t width, uint16_t height);

#ifdef BSP_UVC_FRAME_POOL
/* Return storage for this format and size, or NULL to use the default pool. */
uint8_t *uvc_board_frame_buffer(unsigned index, uint8_t format, uint16_t width, uint16_t height, uint32_t bytes);
#endif

/* Camera controls shared by the shell and the RT-AK application. */
#define USBH_UVC_HAS_STREAM_CONTROL 1
int uvc_start_qvga_yuyv(void);
int uvc_stop_capture(void);
int uvc_capture_running(void);
#define USBH_UVC_HAS_CAPTURE_PROGRESS 1
void uvc_capture_progress(uint32_t *frames, uint32_t *age_ms, uint32_t *restarts);
#ifdef RTAK_BSP
int uvc_board_reset_camera_host(void);
#endif

#ifdef __cplusplus
}
#endif

#endif /* USBH_UVC_DISPLAY_HOOK_H */
