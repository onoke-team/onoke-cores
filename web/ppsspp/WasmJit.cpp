#ifdef __EMSCRIPTEN__

#include <cstddef>
#include <cstring>
#include <cmath>
#include <cstdio>
#include <emscripten.h>

#include "Common/Math/math_util.h"
#include "Core/MemMap.h"
#include "Core/MIPS/MIPS.h"
#include "Core/MIPS/MIPSVFPUUtils.h"
#include "Core/MIPS/IR/IRInst.h"
#include "Core/MIPS/IR/WasmJit.h"

#ifdef mips
#undef mips
#endif

u32 g_wasmJitFallbacks[256];
u32 g_wasmJitModules, g_wasmJitBlocks, g_wasmJitEntries, g_wasmJitInterpreted;
double g_wasmJitMs;

void WasmJitReport() {
	static u32 before[256];
	static u32 e0, i0;
	printf("JIT %u modules, %u blocks, %.0f ms, %u entries, %u interpreted;", g_wasmJitModules, g_wasmJitBlocks, g_wasmJitMs, g_wasmJitEntries - e0, g_wasmJitInterpreted - i0);
	e0 = g_wasmJitEntries;
	i0 = g_wasmJitInterpreted;
	for (int k = 0; k < 6; k++) {
		int best = 0;
		for (int i = 1; i < 256; i++) {
			if (g_wasmJitFallbacks[i] - before[i] > g_wasmJitFallbacks[best] - before[best])
				best = i;
		}
		const IRMeta *m = GetIRMeta((IROp)best);
		printf(" %s %u", m ? m->name : "?", g_wasmJitFallbacks[best] - before[best]);
		before[best] = g_wasmJitFallbacks[best];
	}
	memcpy(before, g_wasmJitFallbacks, sizeof(before));
	printf("\n");
}
bool g_wasmJitKeepTemps;  // for the test

// ── What the modules call ──────────────────────────────────────────────────

// Any instruction that doesn't leave the block.
static void HelperOne(u32 word, u32 constant) {
	IRInst two[2];
	memcpy(&two[0], &word, 4);
	two[0].constant = constant;
	two[1] = IRInst{ IROp::ExitToConst };
#ifdef ONOKE_SPEED
	g_wasmJitFallbacks[word & 0xFF]++;
#endif
	IRInterpret(currentMIPS, two);
}

// The rest of the block, from this instruction.
static u32 HelperRest(u32 offset) {
	return IRInterpret(currentMIPS, WasmJitArenaInst(offset));
}

// Same as the interpreter: 0 nearest, 1 truncate, 2 up, 3 down.
static u32 HelperRound(float value, u32 mode) {
	if (my_isnanorinf(value))
		return my_isinf(value) && value < 0.0f ? 0x80000000 : 0x7FFFFFFF;
	switch (mode) {
	case 0: return (u32)(int)round_ieee_754(value);
	case 1: return (u32)(int)value;
	case 2: return (u32)(int)ceilf(value);
	default: return (u32)(int)floorf(value);
	}
}

static u32 HelperCvtScaledWS(float src, u32 src2) {
	if (my_isnan(src))
		return 0x7FFFFFFF;
	float mult = (float)(1UL << (src2 & 0x1F));
	double sv = src * mult;
	if (sv > (double)0x7fffffff)
		return 0x7FFFFFFF;
	if (sv <= (double)(int)0x80000000)
		return 0x80000000;
	switch (src2 >> 6) {
	case 0: return (u32)(int)round_ieee_754(sv);
	case 1: return (u32)(src >= 0 ? (int)floor(sv) : (int)ceil(sv));
	case 2: return (u32)(int)ceil(sv);
	default: return (u32)(int)floor(sv);
	}
}

static float HelperSin(float v) { return vfpu_sin(v); }
static float HelperCos(float v) { return vfpu_cos(v); }
static float HelperAsin(float v) { return vfpu_asin(v); }

EM_JS(int, onoke_jit_link, (const u8 *p, int n, int slot, int a, int b, int c, int d, int s, int f, int g), {
	try {
		const module = new WebAssembly.Module(HEAPU8.slice(p, p + n));
		const get = (i) => wasmTable.get(i);
		const instance = new WebAssembly.Instance(module, { 'e': {
			'm': wasmMemory, 'a': get(a), 'b': get(b), 'c': get(c), 'd': get(d), 's': get(s), 'f': get(f), 'g': get(g),
		} });
		if (!slot) {
			slot = wasmTable.length;
			wasmTable.grow(1);
		}
		wasmTable.set(slot, instance.exports['r']);
		return slot;
	} catch (e) {
		console.error('PSP JIT: ' + e);
		return 0;
	}
});

static std::vector<int> g_slots;
static size_t g_slotsUsed = 0;
static size_t g_slotsToDrop = 0;

// Lets go of the modules in these slots: the browser frees them.
EM_JS(void, onoke_jit_drop, (const int *slots, int n), {
	for (let i = 0; i < n; i++)
		wasmTable.set(HEAP32[(slots >> 2) + i], null);
});

int WasmJitModules() {
	return (int)g_slotsUsed;
}

int WasmJitLink(const std::vector<u8> &m) {
	if (g_slotsToDrop) {
		onoke_jit_drop(g_slots.data(), (int)g_slotsToDrop);
		g_slotsToDrop = 0;
	}
	int slot = g_slotsUsed < g_slots.size() ? g_slots[g_slotsUsed] : 0;
	int made = onoke_jit_link(m.data(), (int)m.size(), slot, (int)&HelperOne, (int)&HelperRest,
		(int)&HelperSin, (int)&HelperCos, (int)&HelperAsin, (int)&HelperRound, (int)&HelperCvtScaledWS);
	if (!made)
		return 0;
	if (!slot)
		g_slots.push_back(made);
	g_slotsUsed++;
	return made;
}

void WasmJitReset() {
	// Loading a state gets here from another thread, whose table doesn't have these slots:
	// the emulator's own lets go of them, before it links the next one.
	if (g_slotsUsed > g_slotsToDrop)
		g_slotsToDrop = g_slotsUsed;
	g_slotsUsed = 0;
}

void WasmJitForgetThread() {
	g_slots.clear();
	g_slotsUsed = 0;
	g_slotsToDrop = 0;
}

// ── Code ───────────────────────────────────────────────────────────────────

namespace {

enum : u8 { I32 = 0x7F, I64 = 0x7E, F32 = 0x7D, V128 = 0x7B };
enum { IMPORTED = 7, F_ONE = 0, F_REST, F_SIN, F_COS, F_ASIN, F_ROUND, F_CVT, F_RUN };

// Words of MIPSState.
enum { R_PC = 241, R_DOWNCOUNT = 248 };
static_assert(offsetof(MIPSState, pc) == R_PC * 4, "MIPSState changed");
static_assert(offsetof(MIPSState, lo) == IRREG_LO * 4, "MIPSState changed");
static_assert(offsetof(MIPSState, fpcond) == IRREG_FPCOND * 4, "MIPSState changed");
static_assert(offsetof(MIPSState, downcount) == R_DOWNCOUNT * 4, "MIPSState changed");
static_assert(offsetof(MIPSState, vfpuCtrl) == IRREG_VFPU_CTRL_BASE * 4, "MIPSState changed");

typedef std::vector<u8> Bytes;

void U(Bytes &b, u32 v) {
	do {
		u8 c = v & 0x7F;
		v >>= 7;
		b.push_back(v ? c | 0x80 : c);
	} while (v);
}

void S64(Bytes &b, s64 v) {
	while (true) {
		u8 c = v & 0x7F;
		v >>= 7;
		if ((v == 0 && !(c & 0x40)) || (v == -1 && (c & 0x40))) {
			b.push_back(c);
			return;
		}
		b.push_back(c | 0x80);
	}
}

void Append(Bytes &b, const Bytes &o) { b.insert(b.end(), o.begin(), o.end()); }

void Section(Bytes &out, u8 id, const Bytes &content) {
	out.push_back(id);
	U(out, (u32)content.size());
	Append(out, content);
}

// One function for all the blocks. The integer registers live in locals from entry to exit;
// the float ones only within a block.
class RegionGen {
public:
	RegionGen(const std::vector<WasmJitBlock> &blocks) : blocks_(blocks), base_((u32)(uintptr_t)Memory::base) {
		types_.push_back(I32);  // the way out: LEAVE
	}
	Bytes Generate();

private:
	struct Word { int local = -1; bool valid = false; bool dirty = false; bool isConst = false; u32 c = 0; };
	struct Quad { int local = -1; bool valid = false; };

	void Op(u8 o) { code_.push_back(o); }
	void Simd(u32 o) { code_.push_back(0xFD); U(code_, o); }
	void Const(u32 v) { Op(0x41); S64(code_, (s32)v); }
	void ConstF(u32 bits) { Op(0x43); for (int i = 0; i < 4; i++) Op((u8)(bits >> (i * 8))); }
	int NewLocal(u8 type) { types_.push_back(type); return (int)types_.size() + 1; }  // 0 and 1 are the parameters
	void Get(int l) { Op(0x20); U(code_, l); }
	void Set(int l) { Op(0x21); U(code_, l); }
	void Tee(int l) { Op(0x22); U(code_, l); }
	int Scratch(int i, u8 type) {
		int &l = scratch_[type == I32 ? 0 : type == I64 ? 1 : type == F32 ? 2 : 3][i];
		if (l < 0)
			l = NewLocal(type);
		return l;
	}
	void Mem(u8 op, u32 offset, int align = 0) { Op(op); U(code_, align); U(code_, offset); }
	void Call(int f) { Op(0x10); U(code_, f); }
	void Return() { Op(0x0F); }

	static bool TempR(int n) { return n >= 192 && n < 208; }
	enum { ENTRY = 1, LEAVE = 2 };
	static bool Shared(int n) { return !TempR(n) && n != R_PC; }
	static bool TempF(int n) { return n >= 192; }

	void GetR(int n) {
		if (n == 0) {
			Const(0);
			return;
		}
		Word &w = r_[n];
		if (w.isConst) {
			Const(w.c);
			return;
		}
		if (w.valid) {
			Get(w.local);
			return;
		}
#ifdef ONOKE_SPEED
		if (TempR(n) && !afterCall_)
			printf("JIT: temporary %d of %08x read before it is written\n", n, block_.addr);
#endif
		if (w.local < 0)
			w.local = NewLocal(I32);
		if (Shared(n)) {
			used_[n] = true;
			Get(w.local);
			return;
		}
		Get(0);
		Mem(0x28, n * 4, 2);
		Tee(w.local);
		w.valid = true;
		w.dirty = false;
	}
	void SetR(int n) {
		if (n == 0) {
			Op(0x1A);
			return;
		}
		Word &w = r_[n];
		if (w.local < 0)
			w.local = NewLocal(I32);
		Set(w.local);
		w.valid = true;
		w.dirty = true;
		w.isConst = false;
		if (Shared(n))
			used_[n] = written_[n] = true;
	}
	void SetRConst(int n, u32 c) {
		if (n == 0)
			return;
		Word &w = r_[n];
		if (w.local < 0)
			w.local = NewLocal(I32);
		if (Shared(n))
			used_[n] = written_[n] = true;
		w.isConst = true;
		w.c = c;
		w.valid = false;
		w.dirty = true;
	}
	bool IsConst(int n, u32 *c) const {
		if (n == 0) {
			*c = 0;
			return true;
		}
		*c = r_[n].c;
		return r_[n].isConst;
	}
	void GetF(int n) {
		Word &w = f_[n];
		if (w.valid) {
			Get(w.local);
			return;
		}
		if (w.local < 0)
			w.local = NewLocal(F32);
		if (v_[n >> 2].valid) {
			Get(v_[n >> 2].local);
			Simd(0x1F);
			Op(n & 3);
		} else {
			Get(0);
			Mem(0x2A, 128 + n * 4, 2);
		}
		Tee(w.local);
		w.valid = true;
		w.dirty = false;
	}
	void SetF(int n) {
		Word &w = f_[n];
		if (w.local < 0)
			w.local = NewLocal(F32);
		Set(w.local);
		w.valid = true;
		w.dirty = true;
		v_[n >> 2].valid = false;
	}
	void GetFI(int n) {
		if (!f_[n].valid && !v_[n >> 2].valid) {
			Get(0);
			Mem(0x28, 128 + n * 4, 2);
			return;
		}
		GetF(n);
		Op(0xBC);
	}
	void SetFI(int n) {
		Op(0xBE);
		SetF(n);
	}
	void StoreF(int n) {
		Get(0);
		Get(f_[n].local);
		Mem(0x38, 128 + n * 4, 2);
	}
	void GetV(int n) {
		Quad &q = v_[n >> 2];
		if (q.valid) {
			Get(q.local);
			return;
		}
		for (int i = n; i < n + 4; i++) {
			if (f_[i].dirty) {
				StoreF(i);
				f_[i].dirty = false;
			}
		}
		if (q.local < 0)
			q.local = NewLocal(V128);
		Get(0);
		Simd(0);
		U(code_, 2);
		U(code_, 128 + n * 4);
		Tee(q.local);
		q.valid = true;
	}
	void SetV(int n) {
		Quad &q = v_[n >> 2];
		if (q.local < 0)
			q.local = NewLocal(V128);
		Set(q.local);
		Get(0);
		Get(q.local);
		Simd(11);
		U(code_, 2);
		U(code_, 128 + n * 4);
		q.valid = true;
		for (int i = n; i < n + 4; i++)
			f_[i].valid = f_[i].dirty = false;
	}

	// What is only of this block goes to memory; constants of the shared registers, to their locals.
	// What it knows stays true, so it can go inside an if.
	void EndBlock(bool leaving) {
		leaving = leaving && !g_wasmJitKeepTemps;
		for (int n = 1; n < 256; n++) {
			if (Shared(n)) {
				if (r_[n].isConst) {
					Const(r_[n].c);
					Set(r_[n].local);
				}
				continue;
			}
			if (!r_[n].dirty || (leaving && TempR(n)))
				continue;
			Get(0);
			if (r_[n].isConst)
				Const(r_[n].c);
			else
				Get(r_[n].local);
			Mem(0x36, n * 4, 2);
		}
		for (int n = 0; n < 224; n++) {
			if (f_[n].dirty && !(leaving && TempF(n)))
				StoreF(n);
		}
	}
	void StoreShared() {
		for (int n = 1; n < 256; n++) {
			if (written_[n]) {
				Get(0);
				Get(r_[n].local);
				Mem(0x36, n * 4, 2);
			}
		}
	}
	void LoadShared() {
		for (int n = 1; n < 256; n++) {
			if (used_[n]) {
				Get(0);
				Mem(0x28, n * 4, 2);
				Set(r_[n].local);
			}
		}
	}
	void Forget() {
		for (auto &w : r_) w.valid = w.dirty = w.isConst = false;
		for (auto &w : f_) w.valid = w.dirty = false;
		for (auto &q : v_) q.valid = false;
	}

	void Address(const IRInst &i) {
		u32 c;
		if (IsConst(i.src1, &c)) {
			Const((c + i.constant) & 0x3FFFFFFF);
			return;
		}
		GetR(i.src1);
		if (i.constant) {
			Const(i.constant);
			Op(0x6A);
		}
		Const(0x3FFFFFFF);
		Op(0x71);
	}

	void One(const IRInst &i) {
		EndBlock(false);
		StoreShared();
		u32 word;
		memcpy(&word, &i, 4);
		Const(word);
		Const(i.constant);
		Call(F_ONE);
		LoadShared();
		Forget();
		afterCall_ = true;
	}
	void Rest(int index) {
		EndBlock(false);
		StoreShared();
		Const(block_.arenaOffset + index);
		Call(F_REST);
		Return();
	}

	// Go on in another block of the region, if there is time left and the game's code is still that one.
	void JumpTo(int k) {
		const u32 target = blocks_[k].addr;
		const int ahead = (int)blocks_.size() - 1 - index_ + nested_;  // depth of the loop
		Get(0);
		Const(target);
		Mem(0x36, R_PC * 4, 2);
		if (k <= index_) {
			Const(k);
			Set(ENTRY);
		}
		GetR(R_DOWNCOUNT);
		Const(0);
		Op(0x4E);
		Const(target & 0x3FFFFFFF);
		Mem(0x28, base_, 2);
		Const(MIPS_EMUHACK_OPCODE | blocks_[k].arenaOffset);
		Op(0x46);
		Op(0x71);
		Op(0x0D);
		U(code_, k > index_ ? k - index_ - 1 + nested_ : ahead);
	}
	void Leave() {
		Set(LEAVE);
		Op(0x0C);
		U(code_, (u32)blocks_.size() - index_ + nested_);
	}
	void ExitTo(u32 target) {
		EndBlock(true);
		for (size_t i = 0; i < blocks_.size(); i++) {
			if (blocks_[i].addr == target) {
				JumpTo((int)i);
				break;
			}
		}
		Const(target);
		Leave();
	}
	void ExitToReg(int n) {
		int pc = Scratch(3, I32);
		GetR(n);
		Set(pc);
		EndBlock(true);
		// Usually a return to one of the calls of the region.
		for (int k : returns_) {
			Get(pc);
			Const(blocks_[k].addr);
			Op(0x46);
			Op(0x04);
			Op(0x40);
			nested_++;
			JumpTo(k);
			nested_--;
			Op(0x0B);
		}
		Get(pc);
		Leave();
	}
	void ExitIf(u32 target) {
		Op(0x04);
		Op(0x40);
		nested_++;
		ExitTo(target);
		nested_--;
		Op(0x0B);
	}

	void Bin(const IRInst &i, u8 op) { GetR(i.src1); GetR(i.src2); Op(op); SetR(i.dest); }
	void BinC(const IRInst &i, u8 op) { GetR(i.src1); Const(i.constant); Op(op); SetR(i.dest); }
	void BinOpt(const IRInst &i, u8 op) { GetR(i.dest); Const(i.constant); Op(op); SetR(i.dest); }
	void BinImm(const IRInst &i, u8 op) { GetR(i.src1); Const(i.src2); Op(op); SetR(i.dest); }
	void Un(const IRInst &i, u8 op) { GetR(i.src1); Op(op); SetR(i.dest); }
	void FBin(const IRInst &i, u8 op) { GetF(i.src1); GetF(i.src2); Op(op); SetF(i.dest); }
	void FUn(const IRInst &i, u8 op) { GetF(i.src1); Op(op); SetF(i.dest); }
	void VBin(const IRInst &i, u32 op) { GetV(i.src1); GetV(i.src2); Simd(op); SetV(i.dest); }
	void Load(const IRInst &i, u8 op) { Address(i); Mem(op, base_); SetR(i.dest); }
	void Store(const IRInst &i, u8 op) { Address(i); GetR(i.src3); Mem(op, base_); }

	void Mult(bool isSigned, int accumulate);
	void Divide(bool isSigned);
	void MinMax(const IRInst &i, bool max);
	void FMinMax(const IRInst &i, bool max);
	void Clamp(const IRInst &i, float lo);
	void CompareVfpu(int op, int a, int b);
	// True if the block ends here.
	bool Inst(const IRInst &i, int index);

	const std::vector<WasmJitBlock> &blocks_;
	WasmJitBlock block_{};
	int index_ = 0;   // block
	int nested_ = 0;  // ifs open around the code
	std::vector<int> returns_;
	u32 base_;
	Bytes code_;
	std::vector<u8> types_;
	Word r_[256];
	bool used_[256] = {};     // loaded when it enters
	bool written_[256] = {};  // stored when it leaves
	Word f_[256];
	Quad v_[64];
	bool afterCall_ = false;
	int scratch_[4][4] = { { -1, -1, -1, -1 }, { -1, -1, -1, -1 }, { -1, -1, -1, -1 }, { -1, -1, -1, -1 } };
};

// Operands on the stack.
void RegionGen::Mult(bool isSigned, int accumulate) {
	int t = Scratch(0, I64), b = Scratch(0, I32);
	Set(b);
	Op(isSigned ? 0xAC : 0xAD);
	Get(b);
	Op(isSigned ? 0xAC : 0xAD);
	Op(0x7E);
	if (accumulate) {
		Set(t);
		GetR(IRREG_LO);
		Op(0xAD);
		GetR(IRREG_HI);
		Op(0xAD);
		Op(0x42);
		S64(code_, 32);
		Op(0x86);
		Op(0x84);
		Get(t);
		Op(accumulate > 0 ? 0x7C : 0x7D);
	}
	Tee(t);
	Op(0xA7);
	SetR(IRREG_LO);
	Get(t);
	Op(0x42);
	S64(code_, 32);
	Op(0x88);
	Op(0xA7);
	SetR(IRREG_HI);
}

void RegionGen::Divide(bool isSigned) {
	int a = Scratch(0, I32), b = Scratch(1, I32), lo = Scratch(2, I32), hi = Scratch(3, I32);
	Set(b);
	Set(a);
	Get(b);
	Op(0x45);
	Op(0x04); Op(0x40);  // divided by zero
	if (isSigned) {
		Const(1); Const(-1); Get(a); Const(0); Op(0x48); Op(0x1B);
	} else {
		Const(0xFFFF); Const(-1); Get(a); Const(0xFFFF); Op(0x4D); Op(0x1B);
	}
	Set(lo);
	Get(a); Set(hi);
	Op(0x05);
	if (isSigned) {
		Get(a); Const(0x80000000); Op(0x46); Get(b); Const(-1); Op(0x46); Op(0x71);
		Op(0x04); Op(0x40);
		Const(0x80000000); Set(lo); Const(-1); Set(hi);
		Op(0x05);
		Get(a); Get(b); Op(0x6D); Set(lo); Get(a); Get(b); Op(0x6F); Set(hi);
		Op(0x0B);
	} else {
		Get(a); Get(b); Op(0x6E); Set(lo); Get(a); Get(b); Op(0x70); Set(hi);
	}
	Op(0x0B);
	Get(lo); SetR(IRREG_LO);
	Get(hi); SetR(IRREG_HI);
}

void RegionGen::MinMax(const IRInst &i, bool max) {
	int a = Scratch(0, I32), b = Scratch(1, I32);
	GetR(i.src1); Set(a);
	GetR(i.src2); Set(b);
	Get(a); Get(b); Get(a); Get(b);
	Op(max ? 0x4A : 0x48);
	Op(0x1B);
	SetR(i.dest);
}

void RegionGen::FMinMax(const IRInst &i, bool max) {
	int a = Scratch(0, F32), b = Scratch(1, F32), ia = Scratch(0, I32), ib = Scratch(1, I32);
	GetF(i.src1); Set(a);
	GetF(i.src2); Set(b);
	Get(a); Get(a); Op(0x5B); Get(b); Get(b); Op(0x5B); Op(0x71);
	Op(0x04); Op(F32);
	// std::min / std::max: the first one unless the second wins.
	Get(b); Get(a);
	if (max) { Get(a); Get(b); } else { Get(b); Get(a); }
	Op(0x5D);
	Op(0x1B);
	Op(0x05);
	// With a NaN they are compared as integers, backwards if both are negative.
	Get(a); Op(0xBC); Set(ia);
	Get(b); Op(0xBC); Set(ib);
	Get(a); Get(b);
	Get(ia); Get(ib); Op(max ? 0x4A : 0x48);
	Get(ia); Get(ib); Op(0x71); Const(0); Op(0x48);
	Op(0x73);
	Op(0x1B);
	Op(0x0B);
	SetF(i.dest);
}

void RegionGen::Clamp(const IRInst &i, float lo) {
	int a = Scratch(0, F32);
	u32 bits;
	memcpy(&bits, &lo, 4);
	GetF(i.src1); Set(a);
	ConstF(0x3F800000);
	ConstF(bits); Get(a); Get(a); ConstF(bits); Op(0x5F); Op(0x1B);
	Get(a); ConstF(0x3F800000); Op(0x60);
	Op(0x1B);
	SetF(i.dest);
}

void RegionGen::CompareVfpu(int op, int a, int b) {
	switch (op) {
	case VC_EQ: GetF(a); GetF(b); Op(0x5B); break;
	case VC_NE: GetF(a); GetF(b); Op(0x5C); break;
	case VC_LT: GetF(a); GetF(b); Op(0x5D); break;
	case VC_LE: GetF(a); GetF(b); Op(0x5F); break;
	case VC_GT: GetF(a); GetF(b); Op(0x5E); break;
	case VC_GE: GetF(a); GetF(b); Op(0x60); break;
	case VC_EZ: GetF(a); ConstF(0); Op(0x5B); break;
	case VC_NZ: GetF(a); ConstF(0); Op(0x5C); break;
	case VC_EN: GetF(a); GetF(a); Op(0x5C); break;
	case VC_NN: GetF(a); GetF(a); Op(0x5B); break;
	case VC_EI: case VC_NI:
		GetFI(a); Const(0x7FFFFFFF); Op(0x71); Const(0x7F800000); Op(op == VC_EI ? 0x46 : 0x47); break;
	case VC_ES: case VC_NS:
		GetFI(a); Const(0x7F800000); Op(0x71); Const(0x7F800000); Op(op == VC_ES ? 0x46 : 0x47); break;
	case VC_TR: Const(1); break;
	default: Const(0); break;
	}
}

bool RegionGen::Inst(const IRInst &i, int index) {
	u32 c;
	switch (i.op) {
	case IROp::Vec4Shuffle: case IROp::Vec4Mov: case IROp::Vec4Neg: case IROp::Vec4Abs: case IROp::Vec4ClampToZero:
	case IROp::Vec4Scale:
		if ((i.dest | i.src1) & 3) { One(i); return false; }
		break;
	case IROp::Vec4Blend: case IROp::Vec4Add: case IROp::Vec4Sub: case IROp::Vec4Mul: case IROp::Vec4Div:
		if ((i.dest | i.src1 | i.src2) & 3) { One(i); return false; }
		break;
	case IROp::Vec4Dot:
		if ((i.src1 | i.src2) & 3) { One(i); return false; }
		break;
	case IROp::Vec4Init: case IROp::LoadVec4: case IROp::StoreVec4:
		if (i.dest & 3) { One(i); return false; }
		break;
	default:
		break;
	}

	switch (i.op) {
	case IROp::SetConst: SetRConst(i.dest, i.constant); break;
	case IROp::SetConstF: ConstF(i.constant); SetF(i.dest); break;
	case IROp::Mov:
		if (IsConst(i.src1, &c)) SetRConst(i.dest, c);
		else { GetR(i.src1); SetR(i.dest); }
		break;
	case IROp::Add: Bin(i, 0x6A); break;
	case IROp::Sub: Bin(i, 0x6B); break;
	case IROp::And: Bin(i, 0x71); break;
	case IROp::Or: Bin(i, 0x72); break;
	case IROp::Xor: Bin(i, 0x73); break;
	case IROp::Neg: Const(0); GetR(i.src1); Op(0x6B); SetR(i.dest); break;
	case IROp::Not: GetR(i.src1); Const(-1); Op(0x73); SetR(i.dest); break;
	case IROp::AddConst:
		if (IsConst(i.src1, &c)) SetRConst(i.dest, c + i.constant);
		else BinC(i, 0x6A);
		break;
	case IROp::OptAddConst:
		if (IsConst(i.dest, &c)) SetRConst(i.dest, c + i.constant);
		else BinOpt(i, 0x6A);
		break;
	case IROp::SubConst: BinC(i, 0x6B); break;
	case IROp::AndConst: BinC(i, 0x71); break;
	case IROp::OrConst: BinC(i, 0x72); break;
	case IROp::XorConst: BinC(i, 0x73); break;
	case IROp::OptAndConst: BinOpt(i, 0x71); break;
	case IROp::OptOrConst: BinOpt(i, 0x72); break;
	case IROp::Shl: Bin(i, 0x74); break;
	case IROp::Shr: Bin(i, 0x76); break;
	case IROp::Sar: Bin(i, 0x75); break;
	case IROp::Ror: Bin(i, 0x78); break;
	case IROp::ShlImm: BinImm(i, 0x74); break;
	case IROp::ShrImm: BinImm(i, 0x76); break;
	case IROp::SarImm: BinImm(i, 0x75); break;
	case IROp::RorImm: BinImm(i, 0x78); break;
	case IROp::Slt: Bin(i, 0x48); break;
	case IROp::SltU: Bin(i, 0x49); break;
	case IROp::SltConst: BinC(i, 0x48); break;
	case IROp::SltUConst: BinC(i, 0x49); break;
	case IROp::Clz: Un(i, 0x67); break;
	case IROp::Ext8to32: Un(i, 0xC0); break;
	case IROp::Ext16to32: Un(i, 0xC1); break;
	case IROp::MovZ: GetR(i.src2); GetR(i.dest); GetR(i.src1); Op(0x45); Op(0x1B); SetR(i.dest); break;
	case IROp::MovNZ: GetR(i.src2); GetR(i.dest); GetR(i.src1); Op(0x1B); SetR(i.dest); break;
	case IROp::Max: MinMax(i, true); break;
	case IROp::Min: MinMax(i, false); break;
	case IROp::BSwap16:
		GetR(i.src1); Const(0xFF00FF00); Op(0x71); Const(8); Op(0x76);
		GetR(i.src1); Const(0x00FF00FF); Op(0x71); Const(8); Op(0x74);
		Op(0x72); SetR(i.dest);
		break;
	case IROp::BSwap32:
		GetR(i.src1); Const(8); Op(0x77); Const(0x00FF00FF); Op(0x71);
		GetR(i.src1); Const(8); Op(0x78); Const(0xFF00FF00); Op(0x71);
		Op(0x72); SetR(i.dest);
		break;

	case IROp::MtLo: GetR(i.src1); SetR(IRREG_LO); break;
	case IROp::MtHi: GetR(i.src1); SetR(IRREG_HI); break;
	case IROp::MfLo: GetR(IRREG_LO); SetR(i.dest); break;
	case IROp::MfHi: GetR(IRREG_HI); SetR(i.dest); break;
	case IROp::Mult: GetR(i.src1); GetR(i.src2); Mult(true, 0); break;
	case IROp::MultU: GetR(i.src1); GetR(i.src2); Mult(false, 0); break;
	case IROp::Madd: GetR(i.src1); GetR(i.src2); Mult(true, 1); break;
	case IROp::MaddU: GetR(i.src1); GetR(i.src2); Mult(false, 1); break;
	case IROp::Msub: GetR(i.src1); GetR(i.src2); Mult(true, -1); break;
	case IROp::MsubU: GetR(i.src1); GetR(i.src2); Mult(false, -1); break;
	case IROp::Div: GetR(i.src1); GetR(i.src2); Divide(true); break;
	case IROp::DivU: GetR(i.src1); GetR(i.src2); Divide(false); break;

	case IROp::Load8: Load(i, 0x2D); break;
	case IROp::Load8Ext: Load(i, 0x2C); break;
	case IROp::Load16: Load(i, 0x2F); break;
	case IROp::Load16Ext: Load(i, 0x2E); break;
	case IROp::Load32: Load(i, 0x28); break;
	case IROp::LoadFloat: Address(i); Mem(0x2A, base_); SetF(i.dest); break;
	case IROp::LoadVec4: Address(i); Simd(0); U(code_, 0); U(code_, base_); SetV(i.dest); break;
	case IROp::Store8: Store(i, 0x3A); break;
	case IROp::Store16: Store(i, 0x3B); break;
	case IROp::Store32: Store(i, 0x36); break;
	case IROp::StoreFloat: Address(i); GetF(i.src3); Mem(0x38, base_); break;
	case IROp::StoreVec4: Address(i); GetV(i.src3); Simd(11); U(code_, 0); U(code_, base_); break;

	case IROp::FAdd: FBin(i, 0x92); break;
	case IROp::FSub: FBin(i, 0x93); break;
	case IROp::FDiv: FBin(i, 0x95); break;
	case IROp::FMul: {
		// 0 * infinity gives this NaN and no other.
		int p = Scratch(0, F32), a = Scratch(1, F32), b = Scratch(2, F32);
		GetF(i.src1); Tee(a); GetF(i.src2); Tee(b); Op(0x94); Tee(p);
		Get(p); Op(0x5C);
		Op(0x04); Op(0x40);
		ConstF(0x7FC00000); Get(p);
		Get(a); Get(a); Op(0x5B); Get(b); Get(b); Op(0x5B); Op(0x71);
		Op(0x1B); Set(p);
		Op(0x0B);
		Get(p); SetF(i.dest);
		break;
	}
	case IROp::FMin: FMinMax(i, false); break;
	case IROp::FMax: FMinMax(i, true); break;
	case IROp::FMov: GetF(i.src1); SetF(i.dest); break;
	case IROp::FAbs: FUn(i, 0x8B); break;
	case IROp::FNeg: FUn(i, 0x8C); break;
	case IROp::FSqrt: FUn(i, 0x91); break;
	case IROp::FRSqrt: ConstF(0x3F800000); GetF(i.src1); Op(0x91); Op(0x95); SetF(i.dest); break;
	case IROp::FRecip: ConstF(0x3F800000); GetF(i.src1); Op(0x95); SetF(i.dest); break;
	case IROp::FSin: GetF(i.src1); Call(F_SIN); SetF(i.dest); break;
	case IROp::FCos: GetF(i.src1); Call(F_COS); SetF(i.dest); break;
	case IROp::FAsin: GetF(i.src1); Call(F_ASIN); SetF(i.dest); break;
	case IROp::FSat0_1: Clamp(i, 0.0f); break;
	case IROp::FSatMinus1_1: Clamp(i, -1.0f); break;
	case IROp::FSign:
		// 0 for both zeros, else 1 with the sign.
		ConstF(0);
		GetFI(i.src1); Const(0x80000000); Op(0x71); Const(0x3F800000); Op(0x72); Op(0xBE);
		GetFI(i.src1); Const(0x7FFFFFFF); Op(0x71); Op(0x45);
		Op(0x1B); SetF(i.dest);
		break;
	case IROp::FTrunc: {
		int a = Scratch(0, F32);
		GetF(i.src1); Set(a);
		Get(a); Op(0xFC); Op(0x00);
		Const(0x7FFFFFFF);
		Get(a); Get(a); Op(0x5B);
		Op(0x1B); SetFI(i.dest);
		break;
	}
	case IROp::FRound: GetF(i.src1); Const(0); Call(F_ROUND); SetFI(i.dest); break;
	case IROp::FCeil: GetF(i.src1); Const(2); Call(F_ROUND); SetFI(i.dest); break;
	case IROp::FFloor: GetF(i.src1); Const(3); Call(F_ROUND); SetFI(i.dest); break;
	case IROp::FCvtWS: GetF(i.src1); GetR(IRREG_FCR31); Const(3); Op(0x71); Call(F_ROUND); SetFI(i.dest); break;
	case IROp::FCvtScaledWS: GetF(i.src1); Const(i.src2); Call(F_CVT); SetFI(i.dest); break;
	case IROp::FCvtSW: GetFI(i.src1); Op(0xB2); SetF(i.dest); break;
	case IROp::FCvtScaledSW: {
		float m = 1.0f / (1UL << (i.src2 & 0x1F));
		u32 bits;
		memcpy(&bits, &m, 4);
		GetFI(i.src1); Op(0xB2); ConstF(bits); Op(0x94); SetF(i.dest);
		break;
	}
	case IROp::FMovFromGPR: GetR(i.src1); SetFI(i.dest); break;
	case IROp::OptFCvtSWFromGPR: GetR(i.src1); Op(0xB2); SetF(i.dest); break;
	case IROp::FMovToGPR: GetFI(i.src1); SetR(i.dest); break;
	case IROp::OptFMovToGPRShr8: GetFI(i.src1); Const(8); Op(0x76); SetR(i.dest); break;

	case IROp::FpCondFromReg: GetR(i.dest); SetR(IRREG_FPCOND); break;
	case IROp::FpCondToReg: GetR(IRREG_FPCOND); SetR(i.dest); break;
	case IROp::FpCtrlFromReg:
		GetR(i.src1); Const(0x0181FFFF); Op(0x71); SetR(IRREG_FCR31);
		GetR(IRREG_FCR31); Const(23); Op(0x76); Const(1); Op(0x71); SetR(IRREG_FPCOND);
		break;
	case IROp::FpCtrlToReg:
		GetR(IRREG_FCR31); Const(~(1 << 23)); Op(0x71);
		GetR(IRREG_FPCOND); Const(1); Op(0x71); Const(23); Op(0x74); Op(0x72);
		SetR(IRREG_FCR31);
		GetR(IRREG_FCR31); SetR(i.dest);
		break;
	case IROp::VfpuCtrlToReg: GetR(IRREG_VFPU_CTRL_BASE + i.src1); SetR(i.dest); break;
	case IROp::SetCtrlVFPU: SetRConst(IRREG_VFPU_CTRL_BASE + i.dest, i.constant); break;
	case IROp::SetCtrlVFPUReg: GetR(i.src1); SetR(IRREG_VFPU_CTRL_BASE + i.dest); break;
	case IROp::SetCtrlVFPUFReg: GetFI(i.src1); SetR(IRREG_VFPU_CTRL_BASE + i.dest); break;

	case IROp::FCmp:
		if (i.dest == IRFpCompareMode::False) {
			SetRConst(IRREG_FPCOND, 0);
			break;
		}
		if (i.dest > IRFpCompareMode::LessEqualUnordered)
			break;
		switch (i.dest) {
		case IRFpCompareMode::EitherUnordered: case IRFpCompareMode::EqualUnordered:
			GetF(i.src1); GetF(i.src1); Op(0x5C); GetF(i.src2); GetF(i.src2); Op(0x5C); Op(0x72);
			if (i.dest == IRFpCompareMode::EqualUnordered) { GetF(i.src1); GetF(i.src2); Op(0x5B); Op(0x72); }
			break;
		case IRFpCompareMode::EqualOrdered: GetF(i.src1); GetF(i.src2); Op(0x5B); break;
		case IRFpCompareMode::LessOrdered: GetF(i.src1); GetF(i.src2); Op(0x5D); break;
		case IRFpCompareMode::LessEqualOrdered: GetF(i.src1); GetF(i.src2); Op(0x5F); break;
		case IRFpCompareMode::LessUnordered: GetF(i.src1); GetF(i.src2); Op(0x60); Op(0x45); break;
		default: GetF(i.src1); GetF(i.src2); Op(0x5E); Op(0x45); break;
		}
		SetR(IRREG_FPCOND);
		break;
	case IROp::FCmpVfpuBit: {
		int bit = i.dest >> 4;
		GetR(IRREG_VFPU_CC); Const(~(1 << bit)); Op(0x71);
		CompareVfpu(i.dest & 0xF, i.src1, i.src2);
		Const(bit); Op(0x74); Op(0x72);
		SetR(IRREG_VFPU_CC);
		break;
	}
	case IROp::FCmpVfpuAggregate: {
		u32 mask = i.dest;
		GetR(IRREG_VFPU_CC); Const(~0x30); Op(0x71);
		GetR(IRREG_VFPU_CC); Const(mask); Op(0x71); Const(0); Op(0x47); Const(4); Op(0x74); Op(0x72);
		GetR(IRREG_VFPU_CC); Const(mask); Op(0x71); Const(mask); Op(0x46); Const(5); Op(0x74); Op(0x72);
		SetR(IRREG_VFPU_CC);
		break;
	}
	case IROp::FCmovVfpuCC:
		GetF(i.src1); GetF(i.dest);
		GetR(IRREG_VFPU_CC); Const(i.src2 & 0xF); Op(0x76); Const(1); Op(0x71); Const(i.src2 >> 7); Op(0x46);
		Op(0x1B); SetF(i.dest);
		break;

	case IROp::Vec4Init: {
		static const float values[7][4] = {
			{ 0, 0, 0, 0 }, { 1, 1, 1, 1 }, { -1, -1, -1, -1 }, { 1, 0, 0, 0 }, { 0, 1, 0, 0 }, { 0, 0, 1, 0 }, { 0, 0, 0, 1 },
		};
		if (i.src1 > 6) { One(i); break; }
		Simd(12);
		const u8 *p = (const u8 *)values[i.src1];
		code_.insert(code_.end(), p, p + 16);
		SetV(i.dest);
		break;
	}
	case IROp::Vec4Shuffle:
		GetV(i.src1); GetV(i.src1); Simd(13);
		for (int l = 0; l < 4; l++)
			for (int b = 0; b < 4; b++) Op(((i.src2 >> (l * 2)) & 3) * 4 + b);
		SetV(i.dest);
		break;
	case IROp::Vec4Blend:
		GetV(i.src1); GetV(i.src2); Simd(13);
		for (int l = 0; l < 4; l++)
			for (int b = 0; b < 4; b++) Op((((i.constant >> l) & 1) ? 16 : 0) + l * 4 + b);
		SetV(i.dest);
		break;
	case IROp::Vec4Mov: GetV(i.src1); SetV(i.dest); break;
	case IROp::Vec4Add: VBin(i, 228); break;
	case IROp::Vec4Sub: VBin(i, 229); break;
	case IROp::Vec4Mul: VBin(i, 230); break;
	case IROp::Vec4Div: VBin(i, 231); break;
	case IROp::Vec4Scale: GetV(i.src1); GetF(i.src2); Simd(19); Simd(230); SetV(i.dest); break;
	case IROp::Vec4Neg: GetV(i.src1); Simd(225); SetV(i.dest); break;
	case IROp::Vec4Abs: GetV(i.src1); Simd(224); SetV(i.dest); break;
	case IROp::Vec4ClampToZero:
		GetV(i.src1); Simd(12);
		for (int b = 0; b < 16; b++) Op(0);
		Simd(184);
		SetV(i.dest);
		break;
	case IROp::Vec4Dot: {
		int p = Scratch(0, V128);
		GetV(i.src1); GetV(i.src2); Simd(230); Tee(p); Simd(0x1F); Op(0);
		for (int l = 1; l < 4; l++) { Get(p); Simd(0x1F); Op(l); Op(0x92); }
		SetF(i.dest);
		break;
	}
	case IROp::Vec2Unpack16To31: case IROp::Vec2Unpack16To32: {
		int t = Scratch(0, I32);
		GetFI(i.src1); Set(t);
		Get(t); Const(16); Op(0x74);
		if (i.op == IROp::Vec2Unpack16To31) { Const(1); Op(0x76); }
		SetFI(i.dest);
		Get(t); Const(0xFFFF0000); Op(0x71);
		if (i.op == IROp::Vec2Unpack16To31) { Const(1); Op(0x76); }
		SetFI(i.dest + 1);
		break;
	}
	case IROp::Vec2Pack32To16:
		GetFI(i.src1); Const(16); Op(0x76); GetFI(i.src1 + 1); Const(0xFFFF0000); Op(0x71); Op(0x72); SetFI(i.dest);
		break;
	case IROp::Vec2Pack31To16:
		GetFI(i.src1); Const(15); Op(0x76); Const(0xFFFF); Op(0x71);
		GetFI(i.src1 + 1); Const(1); Op(0x74); Const(0xFFFF0000); Op(0x71); Op(0x72); SetFI(i.dest);
		break;

	case IROp::WasmBlock: GetR(R_DOWNCOUNT); Const(block_.cycles); Op(0x6B); SetR(R_DOWNCOUNT); break;
	case IROp::Downcount: GetR(R_DOWNCOUNT); Const(i.constant); Op(0x6B); SetR(R_DOWNCOUNT); break;
	case IROp::SetPC: GetR(i.src1); SetR(R_PC); break;
	case IROp::SetPCConst: SetRConst(R_PC, i.constant); break;

	case IROp::ExitToConst: ExitTo(i.constant); return true;
	case IROp::ExitToReg: ExitToReg(i.src1); return true;
	case IROp::ExitToPC: ExitToReg(R_PC); return true;
	case IROp::ExitToConstIfEq: GetR(i.src1); GetR(i.src2); Op(0x46); ExitIf(i.constant); break;
	case IROp::ExitToConstIfNeq: GetR(i.src1); GetR(i.src2); Op(0x47); ExitIf(i.constant); break;
	case IROp::ExitToConstIfGtZ: GetR(i.src1); Const(0); Op(0x4A); ExitIf(i.constant); break;
	case IROp::ExitToConstIfGeZ: GetR(i.src1); Const(0); Op(0x4E); ExitIf(i.constant); break;
	case IROp::ExitToConstIfLtZ: GetR(i.src1); Const(0); Op(0x48); ExitIf(i.constant); break;
	case IROp::ExitToConstIfLeZ: GetR(i.src1); Const(0); Op(0x4C); ExitIf(i.constant); break;

	case IROp::ApplyRoundingMode: case IROp::RestoreRoundingMode: case IROp::UpdateRoundingMode:
		break;  // nothing in this build

	case IROp::Break: case IROp::Breakpoint: case IROp::MemoryCheck: case IROp::LogIRBlock:
	case IROp::ValidateAddress8: case IROp::ValidateAddress16: case IROp::ValidateAddress32: case IROp::ValidateAddress128:
	case IROp::ExitToConstIfFpTrue: case IROp::ExitToConstIfFpFalse: case IROp::Nop: case IROp::Bad:
		Rest(index);
		return true;

	default:
		One(i);
		break;
	}
	return false;
}

Bytes RegionGen::Generate() {
	const int count = (int)blocks_.size();
	for (int k = 0; k < count; k++) {
		bool isReturn = false;
		for (const WasmJitBlock &b : blocks_) {
			for (int n = 0; n < b.count; n++)
				isReturn = isReturn || (b.insts[n].op == IROp::SetConst && b.insts[n].dest == MIPS_REG_RA && b.insts[n].constant == blocks_[k].addr);
		}
		if (isReturn && returns_.size() < 6)
			returns_.push_back(k);
	}
	// The first pass only finds out which registers it uses.
	for (int pass = 0; pass < 2; pass++) {
		code_.clear();
		LoadShared();
		Op(0x02); Op(0x40);
		Op(0x03); Op(0x40);
		for (int k = 0; k < count; k++) { Op(0x02); Op(0x40); }
		Get(ENTRY);
		Op(0x0E);
		U(code_, count - 1);
		for (int k = 0; k < count; k++) U(code_, k);
		for (index_ = 0; index_ < count; index_++) {
			Op(0x0B);
			block_ = blocks_[index_];
			Forget();
			afterCall_ = false;
			bool ended = false;
			for (int n = 0; n < block_.count && !ended; n++)
				ended = Inst(block_.insts[n], n);
			if (!ended)
				Op(0x00);
		}
		Op(0x0B);
		Op(0x0B);
		StoreShared();
		Get(LEAVE);
		Op(0x0B);
	}
	Bytes body;
	U(body, (u32)types_.size());
	for (u8 t : types_) {
		U(body, 1);
		body.push_back(t);
	}
	Append(body, code_);
	return body;
}

}  // namespace

std::vector<u8> WasmJitGenerate(const std::vector<WasmJitBlock> &blocks) {
	Bytes out = { 0, 'a', 's', 'm', 1, 0, 0, 0 };

	Section(out, 1, {
		5,
		0x60, 2, I32, I32, 1, I32,  // run
		0x60, 1, I32, 1, I32,       // block, rest
		0x60, 2, I32, I32, 0,       // one
		0x60, 1, F32, 1, F32,
		0x60, 2, F32, I32, 1, I32,
	});

	Bytes imports = { IMPORTED + 1, 1, 'e', 1, 'm', 2, 3, 1, 0x80, 0x80, 4 };
	const char names[] = "abcdsfg";
	const u8 importTypes[] = { 2, 1, 3, 3, 3, 4, 4 };
	for (int i = 0; i < IMPORTED; i++) {
		const u8 one[] = { 1, 'e', 1, (u8)names[i], 0, importTypes[i] };
		imports.insert(imports.end(), one, one + sizeof(one));
	}
	Section(out, 2, imports);

	Section(out, 3, { 1, 0 });
	Section(out, 7, { 1, 1, 'r', 0, F_RUN });
	Bytes code = { 1 };
	Bytes body = RegionGen(blocks).Generate();
	U(code, (u32)body.size());
	Append(code, body);
	Section(out, 10, code);
	return out;
}

#endif
