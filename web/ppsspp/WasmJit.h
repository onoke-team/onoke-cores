#pragma once

// Translates IR blocks to WebAssembly while the game runs. Only for the browser build.
// Whatever it does not translate goes through IRInterpret, one instruction at a time.

#ifdef __EMSCRIPTEN__

#include <vector>
#include "Common/CommonTypes.h"
#include "Core/MIPS/IR/IRInst.h"

struct WasmJitBlock {
	u32 addr;         // MIPS address
	u32 arenaOffset;  // where its IR is
	const IRInst *insts;
	int count;
	u32 cycles;       // of its Downcount, which is gone if it was translated before
};

typedef u32 (*WasmJitFunc)(MIPSState *mips, u32 entry);

// One function: the blocks jump to each other without coming back to the run loop.
std::vector<u8> WasmJitGenerate(const std::vector<WasmJitBlock> &blocks);
// Makes it callable from this thread. 0 if the browser refused it.
int WasmJitLink(const std::vector<u8> &module);
// Forget all modules (their table slots are used again).
void WasmJitReset();
int WasmJitModules();
// The slots were another thread's.
void WasmJitForgetThread();

// Given by the owner of the IR.
const IRInst *WasmJitArenaInst(u32 offset);

extern u32 g_wasmJitFallbacks[256];
extern u32 g_wasmJitModules, g_wasmJitBlocks, g_wasmJitEntries, g_wasmJitInterpreted;
extern double g_wasmJitMs;
// What it has done since the last call.
void WasmJitReport();

#endif
