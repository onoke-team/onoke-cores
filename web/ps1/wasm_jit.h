#ifndef PSX_WASM_JIT_H
#define PSX_WASM_JIT_H
#include <stdint.h>
class PS_CPU;
/* Runs translated code from BACKED_PC. Returns the new timestamp; `again` is 1 when translated code may
 * be tried again right after the instruction the interpreter runs next, 0 to wait for a jump or event. */
int32_t wasm_jit_run(PS_CPU* cpu, int32_t timestamp, int* again);
void wasm_jit_lines_reset(void);            /* the whole instruction cache changed */
extern uint32_t wasm_jit_line[];            /* what each instruction cache line holds; 0 = not known */
extern bool wasm_jit_on;
#ifdef WJ_TRACE
extern int wasm_jit_ref; extern int32_t wasm_jit_ref_ts; extern uint32_t wasm_jit_ref_pc, wasm_jit_ref_bdbt, wasm_jit_ref_ld;
#endif
#endif
