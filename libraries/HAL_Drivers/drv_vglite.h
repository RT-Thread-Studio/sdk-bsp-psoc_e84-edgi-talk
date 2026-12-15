#ifndef DRV_VGLITE_H
#define DRV_VGLITE_H

#include <stdint.h>
#include <rtthread.h>

#ifdef __cplusplus
extern "C" {
#endif

rt_err_t lcd_gpu_events_init(void);
void lcd_gpu_irq_record(void);
void lcd_gpu_reset(void);

#ifdef BSP_LCD_YUY2_BLIT
/* Scale a packed YUYV frame to the panel. On return the GPU has released
 * the input. Zero selects the caller's software renderer. */
int lcd_present_yuyv(const void *pixels, uint16_t width, uint16_t height);
#endif

#ifdef BSP_USING_VGLITE_SHARED_CONTEXT
/* A successful acquire owns the initialized context in thread mode. Submit
 * and finish under the lock. After a failed GPU job call abort under the
 * same lock, then release. Release before waiting for the display or NPU. */
rt_err_t lcd_gpu_acquire(void);
void lcd_gpu_abort(void);
void lcd_gpu_release(void);
#endif

#ifdef __cplusplus
}
#endif
#endif
