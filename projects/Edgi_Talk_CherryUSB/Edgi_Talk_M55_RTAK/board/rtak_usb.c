/* Edgi-Talk USB host priority, DMA coherency and QVGA frame storage. */
#include <rtthread.h>
#ifdef RT_CHERRYUSB_HOST_DWC2_INFINEON
#include "cy_pdl.h"
#include "usbh_core.h"
#include "usbh_video.h"
#ifdef TYPE
#undef TYPE
#endif

extern uint8_t __rtak_usb_rx_start[], __rtak_usb_rx_end[];
static rt_bool_t rx_noncacheable;

/* Only skip maintenance when the current non-secure MPU actually marks
 * the entire dedicated DMA bank Normal, inner and outer non-cacheable. */
static void check_rx_attributes(void)
{
    uintptr_t first = (uintptr_t)__rtak_usb_rx_start, end = (uintptr_t)__rtak_usb_rx_end;
    rt_bool_t suitable = RT_FALSE;
    rt_base_t key = rt_hw_interrupt_disable();
    if (end > first && (MPU->CTRL & MPU_CTRL_ENABLE_Msk)) {
        uint32_t count = (MPU->TYPE & MPU_TYPE_DREGION_Msk) >> MPU_TYPE_DREGION_Pos;
        uint32_t saved = MPU->RNR;
        for (uint32_t i = 0; i < count; ++i) {
            MPU->RNR = i;
            __DSB();
            uint32_t limit = MPU->RLAR;
            uintptr_t base = MPU->RBAR & MPU_RBAR_BASE_Msk;
            uintptr_t last = (limit & MPU_RLAR_LIMIT_Msk) | 31u;
            if (!(limit & MPU_RLAR_EN_Msk) || last < first || base >= end) continue;
            if (suitable || base > first || last < end - 1) {
                suitable = RT_FALSE;
                break;
            }
            uint32_t index = (limit & MPU_RLAR_AttrIndx_Msk) >> MPU_RLAR_AttrIndx_Pos;
            uint32_t mair = index < 4 ? MPU->MAIR0 : MPU->MAIR1;
            suitable = ((mair >> (8u * (index % 4))) & 255u) == 0x44u;
            if (!suitable) break;
        }
        MPU->RNR = saved;
        __DSB();
    }
    rx_noncacheable = suitable;
    rt_hw_interrupt_enable(key);
}

#ifdef BSP_UVC_FRAME_POOL
/* This particular vendor archive assembles frames with CPU stores. Source
 * builds can supply a DMA assembler and keep the board's existing pool. */
static uint8_t qvga_pool[4][320 * 240 * 2]
    __attribute__((section(".rtak_uvc_qvga_pool"), aligned(64)));
uint8_t *uvc_board_frame_buffer(unsigned index, uint8_t format, uint16_t width, uint16_t height, uint32_t bytes)
{
    if (index >= 4 || format != USBH_VIDEO_FORMAT_UNCOMPRESSED || width != 320 ||
        height != 240 || bytes != sizeof(qvga_pool[0]))
        return RT_NULL;
    return qvga_pool[index];
}
#endif

static int uncached_rx(uintptr_t address, size_t bytes)
{
    uintptr_t start = (uintptr_t)__rtak_usb_rx_start, end = (uintptr_t)__rtak_usb_rx_end;
    return rx_noncacheable && address >= start && address < end && bytes <= end - address;
}

void __real_usb_dcache_clean(uintptr_t address, size_t bytes);
void __real_usb_dcache_invalidate(uintptr_t address, size_t bytes);
void __real_usb_dcache_flush(uintptr_t address, size_t bytes);
void __wrap_usb_dcache_clean(uintptr_t address, size_t bytes)
{
    if (uncached_rx(address, bytes)) __DSB();
    else __real_usb_dcache_clean(address, bytes);
}
void __wrap_usb_dcache_invalidate(uintptr_t address, size_t bytes)
{
    if (uncached_rx(address, bytes)) __DSB();
    else __real_usb_dcache_invalidate(address, bytes);
}
void __wrap_usb_dcache_flush(uintptr_t address, size_t bytes)
{
    if (uncached_rx(address, bytes)) __DSB();
    else __real_usb_dcache_flush(address, bytes);
}

int __real_usb_hc_init(struct usbh_bus *bus);
int __wrap_usb_hc_init(struct usbh_bus *bus)
{
    int result = __real_usb_hc_init(bus);
    if (result == 0 && bus->hcd.reg_base == USBHS_BASE) {
        check_rx_attributes();
        /* Service isochronous traffic before the display and NPU IRQs. */
        NVIC_SetPriority(usbhs_interrupt_usbhsctrl_IRQn, 2);
    }
    return result;
}

/* A failed EP0 SETUP can leave the DWC2 port enabled but unable to reset
 * the device. The RTAK board has a single USBHS root port; only restart
 * this controller if the camera is directly attached and its video class
 * is the only bound client. A hub or another active function owns its bus. */
int uvc_board_reset_camera_host(void)
{
    struct usbh_bus *bus = &g_usbhost_bus[0];
    struct usbh_hub *root = &bus->hcd.roothub;
    struct usbh_hubport *port = &root->child[0];
    rt_base_t level = rt_hw_interrupt_disable();
    struct usbh_video *camera = usbh_find_class_instance("/dev/video0");
    if (!camera || camera->hport != port || !port->connected || port->parent != root ||
        root->nports != 1 || bus->hcd.reg_base != USBHS_BASE) {
        rt_hw_interrupt_enable(level);
        return -RT_EBUSY;
    }
    for (unsigned i = 0; i < port->config.config_desc.bNumInterfaces; ++i) {
        const struct usbh_interface *intf = &port->config.intf[i];
        if (intf->class_driver && intf->altsetting[0].intf_desc.bInterfaceClass != USB_DEVICE_CLASS_VIDEO) {
            rt_hw_interrupt_enable(level);
            return -RT_EBUSY;
        }
    }
    uint16_t vid = port->device_desc.idVendor, pid = port->device_desc.idProduct;
    usbh_event_handler_t handler = bus->event_handler;
    rt_hw_interrupt_enable(level);

    rt_kprintf("[rtak] camera open timed out; restarting dedicated USBHS host\n");
    int rc = usbh_deinitialize(0);
    if (rc) return rc;
    /* Give the camera time to leave the old USB session before applying
     * the host reset. Immediate reinitialization can fail even GET_DESCRIPTOR. */
    rt_thread_mdelay(500);
    rc = usbh_initialize(0, USBHS_BASE, handler);
    if (rc) return rc;
    rt_tick_t start = rt_tick_get();
    do {
        rt_thread_mdelay(25);
        level = rt_hw_interrupt_disable();
        camera = usbh_find_class_instance("/dev/video0");
        int ready = camera && camera->hport == port && port->connected &&
                    port->device_desc.idVendor == vid && port->device_desc.idProduct == pid;
        rt_hw_interrupt_enable(level);
        if (ready) {
            rt_kprintf("[rtak] camera re-enumerated after %lu ms\n",
                       (unsigned long)((uint64_t)(rt_tick_get() - start) * 1000U / RT_TICK_PER_SECOND));
            return 0;
        }
    } while (rt_tick_get() - start < 8U * RT_TICK_PER_SECOND);
    return -RT_ETIMEOUT;
}
#endif
