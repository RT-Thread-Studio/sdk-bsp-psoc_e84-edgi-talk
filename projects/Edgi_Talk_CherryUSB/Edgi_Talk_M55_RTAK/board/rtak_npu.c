/* Keep the immutable model in NPU-accessible SoCMEM when it fits. */
#include <rtthread.h>

#if defined(RT_USING_MEMHEAP_AS_HEAP) && defined(BSP_USING_HYPERAM_SIZE) && BSP_USING_HYPERAM_SIZE > 0x800000
#error "The upper 4 MiB of shared HyperRAM is reserved for UVC buffers"
#endif

#if defined(RT_AI_TFLM_ETHOSU) && defined(RT_AI_PORT_E84) && !defined(RT_AI_TESTING)
#include "cy_pdl.h"
#include "ethosu_driver.h"
#include "rt_ai_tflm_ethosu.h"
#include "model.h"
#include <string.h>

extern uint8_t __rtak_cache_start[], __rtak_cache_end[];
static rt_bool_t model_copied;

uint64_t ethosu_address_remap(uint64_t address, int index)
{
    const rt_ai_tflm_config_t *cfg = RTAK_MODEL.config;
    uintptr_t source = (uintptr_t)cfg->model_data;
    size_t capacity = (uintptr_t)__rtak_cache_end - (uintptr_t)__rtak_cache_start;
    (void)index;

    if (address < source || address - source >= cfg->model_bytes || cfg->model_bytes > capacity)
        return address;

    /* The synchronous E84 driver owns the NPU exclusively and resolves
       command/base addresses before publishing the job to hardware. */
    if (!model_copied) {
        memcpy(__rtak_cache_start, cfg->model_data, cfg->model_bytes);
        SCB_CleanDCache_by_Addr(__rtak_cache_start, (int32_t)RT_ALIGN(cfg->model_bytes, 32));
        __DSB();
        model_copied = RT_TRUE;
    }
    return (uintptr_t)__rtak_cache_start + (address - source);
}
#endif
