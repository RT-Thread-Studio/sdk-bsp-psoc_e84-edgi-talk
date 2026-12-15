#include <rtthread.h>

#if defined(BSP_USING_VGLITE_RTTHREAD)
#include "cy_pdl.h"
#include "vg_lite.h"
#include "vg_lite_kernel.h"
#include "vg_lite_hw.h"
#include "vg_lite_hal.h"
#include "drv_vglite.h"

#define GPU_AXI_ERROR (1UL << 31)
static struct rt_event gpu_events;
static rt_bool_t events_ready;

rt_err_t lcd_gpu_events_init(void)
{
    if (!events_ready)
        events_ready = rt_event_init(&gpu_events, "lcdgpu", RT_IPC_FLAG_PRIO) == RT_EOK;
    return events_ready ? RT_EOK : -RT_ERROR;
}

void lcd_gpu_irq_record(void)
{
    uint32_t flags = vg_lite_hal_peek(VG_LITE_INTR_STATUS);
    if (flags && events_ready)
        rt_event_send(&gpu_events, flags);
}

/* The vendor bare-metal wait polls a read-to-clear register. Latch it once
 * in the ISR so an early completion is preserved and the M55 can run the NPU
 * worker while the GPU is drawing. */
int32_t __wrap_vg_lite_hal_wait_interrupt(uint32_t timeout, uint32_t mask, uint32_t *value)
{
    rt_uint32_t flags = 0;
    rt_tick_t ticks = rt_tick_from_millisecond(timeout < 250U ? timeout : 250U);
    rt_err_t err = rt_event_recv(&gpu_events, mask | GPU_AXI_ERROR,
                                 RT_EVENT_FLAG_OR | RT_EVENT_FLAG_CLEAR, ticks, &flags);
    if (value) *value = flags;
    return err == RT_EOK && !(flags & GPU_AXI_ERROR);
}

vg_lite_error_t __real_vg_lite_kernel(vg_lite_kernel_command_t command, void *data);

void lcd_gpu_reset(void)
{
    vg_lite_kernel_reset_t reset = {0};
    __real_vg_lite_kernel(VG_LITE_RESET, &reset);
    __DSB();
}

vg_lite_error_t __wrap_vg_lite_kernel(vg_lite_kernel_command_t command, void *data)
{
    if (command == VG_LITE_SUBMIT) {
        const vg_lite_kernel_submit_t *submit = data;
        SCB_CleanDCache_by_Addr(submit->commands, (int32_t)submit->command_size);
        __DSB();
    }
    return __real_vg_lite_kernel(command, data);
}
#endif
