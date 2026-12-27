#ifndef M64P_WASM_JIT_H
#define M64P_WASM_JIT_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
struct r4300_core;
/* Runs translated code from the current pc. Returns 1 when the pc sits on a new block and the
 * caller only has to look at it again, 0 when the instruction at the pc must be interpreted. */
int wasm_jit_run(struct r4300_core* r4300);
void wasm_jit_page_reset(uint32_t page);
void wasm_jit_clear(void);
extern int wasm_jit_enabled;
#ifdef __cplusplus
}
#endif
#endif
