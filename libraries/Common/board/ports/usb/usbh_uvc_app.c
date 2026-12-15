/*
 * CherryUSB UVC Host Application Layer
 * FPS monitoring, msh commands, video device callbacks, frame processing.
 */

#include <rtthread.h>
#include <rtdevice.h>
#include "usbh_uvc_stream.h"
#include "usbh_uvc_display_hook.h"

#ifdef BSP_USING_DEEPCRAFT_AI
#include "uvc_ai_app.h"
#else
static void uvc_ai_app_enforce_mode(uint8_t *fmt, uint16_t *width, uint16_t *height)
{
    (void)fmt;
    (void)width;
    (void)height;
}

static int uvc_ai_app_start(uint16_t src_width, uint16_t src_height)
{
    (void)src_width;
    (void)src_height;
    return 0;
}

static void uvc_ai_app_process_frame(const struct usbh_videoframe *frame)
{
    (void)frame;
}

static void uvc_ai_app_stop(void)
{
}
#endif

#undef  USB_DBG_TAG
#define USB_DBG_TAG "uvc_app"
#include "usb_log.h"

int uvc_display_init(void);
void uvc_display_frame(struct usbh_videoframe *frame, uint16_t src_w, uint16_t src_h);

/* ---------- frame buffers ---------- */

/*
 * Use one raw-sized backing store for both YUYV and MJPEG.
 * This keeps MJPEG safe even when the camera uses a larger-than-expected
 * compressed frame, while preserving the existing YUYV path.
 */
#define UVC_FRAME_BUF_SIZE  (640 * 480 * 2)
#define UVC_FRAME_BUF_COUNT 4

static USB_MEM_ALIGNX uint8_t frame_buffer[UVC_FRAME_BUF_COUNT][UVC_FRAME_BUF_SIZE]
    __attribute__((section(".m33_m55_shared_hyperram")));
static struct usbh_videoframe frame_pool[UVC_FRAME_BUF_COUNT];

static volatile uint8_t uvc_app_running;
static volatile uint8_t frame_thread_live, fps_thread_live, first_frame, capture_open;
static uint8_t capture_format;
static uint8_t frame_pool_created;
static volatile uint32_t capture_frames, capture_restarts;
static volatile rt_tick_t last_frame_tick;

#define UVC_STALL_TICKS (2U * RT_TICK_PER_SECOND)

#ifdef RTAK_BSP
static volatile uint8_t recovery_requested, restarting;

/* Called from the vendor ISO completion ISR, also during intentional URB
 * cancellation. The frame thread owns recovery and already has a timed wait. */
void __wrap_usbh_video_transfer_abort_callback(void)
{
    if (uvc_app_running && !restarting)
        recovery_requested = 1;
}
#endif

static void close_stream(void)
{
    if (__atomic_exchange_n(&capture_open, 0, __ATOMIC_ACQ_REL))
        usbh_video_stream_stop();
}
#if CONFIG_USB_DBG_LEVEL >= USB_DBG_INFO
static volatile uint32_t g_uvc_display_fps;
static volatile uint32_t g_uvc_display_drop_count;
#endif

static void uvc_filter_empty_formats(struct usbh_video *video_class)
{
    uint8_t read_idx;
    uint8_t write_idx;

    if (video_class == RT_NULL) {
        return;
    }

    /*
     * Some cameras expose an extra VS format entry with zero frames.
     * Keep CherryUSB core unchanged and compact valid entries here,
     * so usbh_video_open() does not pick an empty format.
     */
    write_idx = 0U;
    for (read_idx = 0U; read_idx < video_class->num_of_formats; read_idx++) {
        if (video_class->format[read_idx].num_of_frames == 0U) {
            continue;
        }

        if (write_idx != read_idx) {
            video_class->format[write_idx] = video_class->format[read_idx];
        }
        write_idx++;
    }

    if (write_idx != video_class->num_of_formats) {
        USB_LOG_WRN("UVC filter empty format: %u -> %u\r\n",
                    video_class->num_of_formats, write_idx);
        video_class->num_of_formats = write_idx;
    }
}

/* ---------- CherryUSB video class callbacks ---------- */

void usbh_video_run(struct usbh_video *video_class)
{
    uvc_filter_empty_formats(video_class);
    USB_LOG_INFO("UVC device connected\r\n");
#if CONFIG_USB_DBG_LEVEL >= USB_DBG_INFO
    usbh_video_list_info(video_class);
#endif
}

void usbh_video_stop(struct usbh_video *video_class)
{
    USB_LOG_INFO("UVC device disconnected\r\n");
    uvc_app_running = 0;
    close_stream();
}

/* ---------- FPS print thread ---------- */

#if CONFIG_USB_DBG_LEVEL >= USB_DBG_INFO
extern volatile uint32_t g_uvc_fps;
extern volatile uint32_t video_complete_count;

static void uvc_display_fps_record(void)
{
    static uint32_t frame_count;
    static rt_tick_t tick_last;
    rt_tick_t tick_now;
    rt_tick_t tick_delta;

    frame_count++;
    if ((frame_count % 10U) != 0U) {
        return;
    }

    tick_now = rt_tick_get();
    if (tick_last == 0U) {
        tick_last = tick_now;
        return;
    }

    tick_delta = tick_now - tick_last;
    if (tick_delta > 0U) {
        g_uvc_display_fps = (10U * RT_TICK_PER_SECOND) / tick_delta;
    }
    tick_last = tick_now;
}
#endif

static uvc_yuyv_consumer_t frame_consumer;

void uvc_set_yuyv_consumer(uvc_yuyv_consumer_t consumer)
{
    __atomic_store_n(&frame_consumer, consumer, __ATOMIC_RELEASE);
}

void uvc_present_yuyv(uint8_t *data, uint16_t width, uint16_t height)
{
    struct usbh_videoframe frame;
    frame.frame_buf = data;
    frame.frame_size = (uint32_t)width * height * 2U;
    frame.frame_bufsize = frame.frame_size;
    frame.frame_format = USBH_VIDEO_FORMAT_UNCOMPRESSED;
    uvc_display_frame(&frame, width, height);
}

static void uvc_frame_keep_latest(struct usbh_videoframe **frame)
{
    struct usbh_videoframe *latest = *frame;
    struct usbh_videoframe *queued;

    while (usbh_video_stream_dequeue(&queued, 0) == 0) {
        usbh_video_stream_enqueue(latest);
        latest = queued;
#if CONFIG_USB_DBG_LEVEL >= USB_DBG_INFO
        g_uvc_display_drop_count++;
#endif
    }

    *frame = latest;
}

#if CONFIG_USB_DBG_LEVEL >= USB_DBG_INFO
static void uvc_fps_thread_entry(void *arg)
{
    while (uvc_app_running) {
        if (!__atomic_load_n(&frame_consumer, __ATOMIC_ACQUIRE)) {
            USB_LOG_INFO("UVC fps:%d disp:%d drop:%u urb:%d\r\n",
                         (int)g_uvc_fps, (int)g_uvc_display_fps,
                         (unsigned)g_uvc_display_drop_count,
                         (int)video_complete_count);
        }
        rt_thread_mdelay(3000);
    }
    fps_thread_live = 0;
}
#endif

/* ---------- frame consumer thread ---------- */

static uint16_t uvc_cam_w, uvc_cam_h;

#ifdef RTAK_BSP
static void restart_capture(void)
{
    /* No frame is borrowed while the consumer is in this timeout path.
     * RT-AK snapshots have their own storage. Stop waits for this worker. */
    restarting = 1;
    const char *reason = recovery_requested ? "transfer abort" : "no USB completions";
    recovery_requested = 0;
    first_frame = 0;
    USB_LOG_WRN("UVC capture recovery: %s (%lu frames, %lu URBs)\r\n",
                reason, (unsigned long)capture_frames, (unsigned long)video_complete_count);
    close_stream();
    rt_thread_mdelay(30);
    if (uvc_app_running && usbh_find_class_instance("/dev/video0")) {
        capture_open = 1;
        usbh_video_stream_start(uvc_cam_w, uvc_cam_h, capture_format);
        capture_restarts++;
    }
    restarting = 0;
}
#endif

static void uvc_frame_thread_entry(void *arg)
{
    struct usbh_videoframe *frame;
#if CONFIG_USB_DBG_LEVEL >= USB_DBG_INFO
    uint32_t frame_count = 0;
#endif
    int ret;
    uint16_t stream_w;
    uint16_t stream_h;
#ifdef RTAK_BSP
    uint32_t completions = video_complete_count;
    rt_tick_t last_progress = rt_tick_get();
#endif

    /* initialise display output */
    uvc_display_init();
    (void)uvc_ai_app_start(uvc_cam_w, uvc_cam_h);

    while (uvc_app_running) {
        ret = usbh_video_stream_dequeue(&frame, RT_TICK_PER_SECOND);
        if (ret < 0) {
#ifdef RTAK_BSP
            rt_tick_t now = rt_tick_get();
            if (completions != video_complete_count) {
                completions = video_complete_count;
                last_progress = now;
            }
            if (uvc_app_running && capture_frames &&
                (recovery_requested || now - last_progress >= UVC_STALL_TICKS)) {
                restart_capture();
                completions = video_complete_count;
                last_progress = rt_tick_get();
            }
#endif
            continue;
        }

        uvc_frame_keep_latest(&frame);
        last_frame_tick = rt_tick_get();
        capture_frames++;
        first_frame = 1;
#ifdef RTAK_BSP
        last_progress = last_frame_tick;
        completions = video_complete_count;
#endif

        uvc_yuyv_consumer_t consumer = __atomic_load_n(&frame_consumer, __ATOMIC_ACQUIRE);
#if CONFIG_USB_DBG_LEVEL >= USB_DBG_INFO
        frame_count++;
        if ((frame_count % 30) == 1 && !consumer) {
            USB_LOG_INFO("frame #%d  size=%u fmt=%s\r\n",
                         (int)frame_count, (unsigned)frame->frame_size,
                         frame->frame_format == USBH_VIDEO_FORMAT_MJPEG ?
                             "mjpeg" : "yuyv");
        }
#endif

        usbh_video_stream_get_info(&stream_w, &stream_h, RT_NULL);
        if (consumer && frame->frame_format == USBH_VIDEO_FORMAT_UNCOMPRESSED &&
            consumer(frame->frame_buf, frame->frame_size,
                     stream_w ? stream_w : uvc_cam_w, stream_h ? stream_h : uvc_cam_h)) {
            usbh_video_stream_enqueue(frame);
            continue;
        }
        uvc_ai_app_process_frame(frame);

        /* render frame to LCD */
        uvc_display_frame(frame,
                          stream_w ? stream_w : uvc_cam_w,
                          stream_h ? stream_h : uvc_cam_h);
#if CONFIG_USB_DBG_LEVEL >= USB_DBG_INFO
        uvc_display_fps_record();
#endif

        usbh_video_stream_enqueue(frame);
    }

    uvc_ai_app_stop();
    frame_thread_live = 0;
}

/* ---------- msh commands ---------- */

static int cmd_usbh_uvc_start(int argc, char **argv)
{
    uint8_t fmt = USBH_VIDEO_FORMAT_UNCOMPRESSED;  /* default: YUYV */
    uint16_t w = 320;
    uint16_t h = 240;
    uint32_t frame_bufsize = UVC_FRAME_BUF_SIZE;
    int ret;

    if (capture_open || frame_thread_live || fps_thread_live) {
        USB_LOG_WRN("UVC already running, stop first\r\n");
        return -1;
    }

    if (argc >= 2) {
        fmt = atoi(argv[1]);  /* 0 = YUYV, 1 = MJPEG */
    }
    if (argc >= 4) {
        w = atoi(argv[2]);
        h = atoi(argv[3]);
    }

    uvc_ai_app_enforce_mode(&fmt, &w, &h);

    USB_LOG_INFO("UVC start: %ux%u format=%s\r\n", w, h,
                 fmt == USBH_VIDEO_FORMAT_MJPEG ? "mjpeg" : "yuyv");

    if (fmt == USBH_VIDEO_FORMAT_UNCOMPRESSED) {
        uint32_t yuyv_size = (uint32_t)w * (uint32_t)h * 2U;

        if ((w == 0U) || (h == 0U) || (yuyv_size > UVC_FRAME_BUF_SIZE)) {
            USB_LOG_ERR("Invalid YUYV frame size: %ux%u (%lu)\r\n",
                        w, h, (unsigned long)yuyv_size);
            return -RT_EINVAL;
        }
        frame_bufsize = yuyv_size;
    }

    /* initialise frame pool */
    {
        for (uint32_t i = 0; i < UVC_FRAME_BUF_COUNT; i++) {
            frame_pool[i].frame_buf = frame_buffer[i];
#ifdef BSP_UVC_FRAME_POOL
            uint8_t *buffer = uvc_board_frame_buffer(i, fmt, w, h, frame_bufsize);
            if (buffer) frame_pool[i].frame_buf = buffer;
#endif
            frame_pool[i].frame_bufsize = frame_bufsize;
        }
    }

    uvc_cam_w = w;
    uvc_cam_h = h;
    capture_format = fmt;
    first_frame = 0;
    capture_frames = 0;
    capture_restarts = 0;
    last_frame_tick = rt_tick_get();
#ifdef RTAK_BSP
    recovery_requested = 0;
#endif
#if CONFIG_USB_DBG_LEVEL >= USB_DBG_INFO
    g_uvc_display_fps = 0;
    g_uvc_display_drop_count = 0;
#endif

    if (!frame_pool_created) {
        ret = usbh_video_stream_create(frame_pool, UVC_FRAME_BUF_COUNT);
        if (ret < 0) {
            USB_LOG_ERR("UVC frame pool create failed: %d\r\n", ret);
            return ret;
        }
        /* Every stream start resets this pool of persistent frame descriptors. */
#ifndef RT_CHERRYUSB_HOST_BUILD_FROM_SOURCE
        frame_pool_created = 1;
#endif
    }

    uvc_app_running = 1;
    capture_open = 1;

    /* Establish the consumer before reporting a running stream. */
    rt_thread_t t = rt_thread_create("uvc_frm", uvc_frame_thread_entry, NULL,
                                     65536, 22, 10);
    if (!t) {
        uvc_app_running = 0;
        close_stream();
        return -RT_ENOMEM;
    }
    frame_thread_live = 1;
    rt_thread_startup(t);

#if CONFIG_USB_DBG_LEVEL >= USB_DBG_INFO
    t = rt_thread_create("uvc_fps", uvc_fps_thread_entry, NULL,
                         1024, 20, 10);
    if (t) {
        fps_thread_live = 1;
        rt_thread_startup(t);
    }
#endif

    /* start the video stream (frames are queued inside stream_start) */
    usbh_video_stream_start(w, h, fmt);

    return 0;
}
MSH_CMD_EXPORT_ALIAS(cmd_usbh_uvc_start, usbh_uvc_start,
                     Start UVC stream: usbh_uvc_start [fmt] [w] [h]);

int uvc_capture_running(void)
{
    return uvc_app_running && first_frame && rt_tick_get() - last_frame_tick < UVC_STALL_TICKS;
}

void uvc_capture_progress(uint32_t *frames, uint32_t *age_ms, uint32_t *restarts)
{
    rt_base_t level = rt_hw_interrupt_disable();
    *frames = capture_frames;
    *age_ms = *frames ? (uint32_t)((uint64_t)(rt_tick_get() - last_frame_tick) * 1000U / RT_TICK_PER_SECOND) : 0;
    *restarts = capture_restarts;
    rt_hw_interrupt_enable(level);
}

int uvc_stop_capture(void)
{
    rt_tick_t start = rt_tick_get();
    uvc_app_running = 0;
    /* A dequeued frame must be returned before the stream pool is reset.
     * The optional FPS worker sleeps up to three seconds. */
    while (frame_thread_live || fps_thread_live) {
        if (rt_tick_get() - start >= 4 * RT_TICK_PER_SECOND)
            return -RT_ETIMEOUT;
        rt_thread_mdelay(10);
    }
    close_stream();
    first_frame = 0;
    return 0;
}

static int start_qvga_yuyv(void)
{
    rt_tick_t start = rt_tick_get();
    if (!uvc_app_running) {
        char *args[] = {"usbh_uvc_start", "0", "320", "240"};
        if (!usbh_find_class_instance("/dev/video0")) {
            USB_LOG_ERR("Connect a UVC camera before starting capture\r\n");
            return -RT_ERROR;
        }
        int ret = cmd_usbh_uvc_start(4, args);
        if (ret) return ret;
    } else if (uvc_cam_w != 320 || uvc_cam_h != 240 ||
               capture_format != USBH_VIDEO_FORMAT_UNCOMPRESSED) {
        return -RT_EBUSY;
    }
    while (uvc_app_running && !uvc_capture_running()) {
        if (rt_tick_get() - start >= 4 * RT_TICK_PER_SECOND) {
            int ret = uvc_stop_capture();
            return ret ? ret : -RT_ETIMEOUT;
        }
        rt_thread_mdelay(10);
    }
    return uvc_capture_running() ? 0 : -RT_ERROR;
}

int uvc_start_qvga_yuyv(void)
{
    int ret = start_qvga_yuyv();
#ifdef RTAK_BSP
    if (ret == -RT_ETIMEOUT && !uvc_app_running && !capture_open && !frame_thread_live && !fps_thread_live) {
        /* Stop has joined both workers. The board can re-enumerate its
         * dedicated camera only when no other USB client shares the host. */
        ret = uvc_board_reset_camera_host();
        if (!ret) ret = start_qvga_yuyv();
    }
#endif
    if (ret) USB_LOG_ERR("UVC camera start failed: %d\r\n", ret);
    return ret;
}

static int cmd_usbh_uvc_stop(int argc, char **argv)
{
    int ret = uvc_stop_capture();
    if (ret) return ret;
    USB_LOG_INFO("UVC stopped\r\n");
    return 0;
}
MSH_CMD_EXPORT_ALIAS(cmd_usbh_uvc_stop, usbh_uvc_stop, Stop UVC stream);
