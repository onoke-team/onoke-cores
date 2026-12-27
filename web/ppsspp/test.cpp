// Random blocks run by the interpreter and by the JIT must leave the same registers and memory.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "Core/MemMap.h"
#include "Core/MIPS/MIPS.h"
#include "Core/MIPS/IR/IRInst.h"
#include "Core/MIPS/IR/WasmJit.h"
static std::vector<IRInst> arena;
const IRInst *WasmJitArenaInst(u32 o) { return arena.data() + o; }
extern bool g_wasmJitKeepTemps;
static u32 seed = 1;
static u32 R() { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed; }
static const u32 DATA = 0x08900000, SIZE = 0x2000;
static u32 Value() {
	static const u32 odd[] = { 0, 0x80000000, 0x7F800000, 0xFF800000, 0x7FC00000, 0x3F800000, 0xBF800000, 1, 0xFFFFFFFF, 0x7FFFFFFF, 0x3F000000, 0x4F000000, 0xCF000000, 0xFFFF, 0x40200000, 0x3FC00000 };
	switch (R() % 4) {
	case 0: return odd[R() % 16];
	case 1: { float f = (float)(int)(R() % 2000 - 1000) / 8.0f; u32 v; memcpy(&v, &f, 4); return v; }
	case 2: return R() % 256;
	default: return R();
	}
}
static u8 G() { return R() % 8 == 0 ? IRTEMP_0 + R() % 4 : 1 + R() % 9; }   // 10..12 hold addresses
static u8 F() { return R() % 24; }
static u8 V() { u32 v = R() % 7; return v == 6 ? IRVTEMP_0 : v * 4; }
static bool Make(IRInst &i) {
	i.op = (IROp)(R() % (int)IROp::Bad);
	i.dest = i.src1 = i.src2 = 0;
	i.constant = R() % 2 ? Value() : R() % 64;
	switch (i.op) {
	case IROp::Interpret: case IROp::Syscall: case IROp::SetPC: case IROp::CallReplacement: case IROp::Break: case IROp::Breakpoint: case IROp::MemoryCheck:
	case IROp::ValidateAddress8: case IROp::ValidateAddress16: case IROp::ValidateAddress32: case IROp::ValidateAddress128:
	case IROp::LogIRBlock: case IROp::Nop: case IROp::ExitToConst: case IROp::ExitToReg: case IROp::ExitToPC: case IROp::ExitToConstIfFpTrue: case IROp::ExitToConstIfFpFalse:
	case IROp::Downcount: case IROp::FpCtrlFromReg:
		return false;
	case IROp::SetPCConst: return true;
	case IROp::SetCtrlVFPU: case IROp::SetCtrlVFPUReg: i.dest = R() % 16; i.src1 = G(); return true;
	case IROp::SetCtrlVFPUFReg: i.dest = R() % 16; i.src1 = F(); return true;
	case IROp::VfpuCtrlToReg: i.dest = G(); i.src1 = R() % 16; return true;
	case IROp::Vec4Init: i.dest = V(); i.src1 = R() % 7; return true;
	case IROp::Vec4Shuffle: i.dest = V(); i.src1 = V(); i.src2 = R(); return true;
	case IROp::Vec4Blend: i.constant = R() % 16; i.dest = V(); i.src1 = V(); i.src2 = V(); return true;
	case IROp::Vec4Scale: i.dest = V(); i.src1 = V(); i.src2 = F(); return true;
	case IROp::Vec4Dot: i.dest = F(); i.src1 = V(); i.src2 = V(); return true;
	case IROp::Vec4Unpack8To32: i.dest = V(); i.src1 = F(); return true;
	case IROp::Vec4Pack31To8: case IROp::Vec4Pack32To8: i.dest = F(); i.src1 = V(); return true;
	case IROp::Vec2Unpack16To31: case IROp::Vec2Unpack16To32: i.dest = F() & ~1; i.src1 = F(); return true;
	case IROp::Vec2ClampToZero: i.dest = F() & ~1; i.src1 = F() & ~1; return true;
	case IROp::Vec2Pack31To16: case IROp::Vec2Pack32To16: i.dest = F(); i.src1 = F() & ~1; return true;
	case IROp::Vec4Mov: case IROp::Vec4Add: case IROp::Vec4Sub: case IROp::Vec4Mul: case IROp::Vec4Div: case IROp::Vec4Neg: case IROp::Vec4Abs:
	case IROp::Vec4DuplicateUpperBitsAndShift1: case IROp::Vec4ClampToZero:
		i.dest = V(); i.src1 = V(); i.src2 = V(); return true;
	case IROp::FCmp: i.dest = R() % 8; i.src1 = F(); i.src2 = F(); return true;
	case IROp::FCmpVfpuBit: i.dest = (R() % 16) | ((R() % 6) << 4); i.src1 = F(); i.src2 = F(); return true;
	case IROp::FCmpVfpuAggregate: i.dest = R() % 16; return true;
	case IROp::FCmovVfpuCC: i.dest = F(); i.src1 = F(); i.src2 = (R() % 6) | ((R() & 1) << 7); return true;
	case IROp::FCvtScaledWS: case IROp::FCvtScaledSW: i.dest = F(); i.src1 = F(); i.src2 = (R() % 32) | ((R() % 4) << 6); return true;
	case IROp::ShlImm: case IROp::ShrImm: case IROp::SarImm: case IROp::RorImm: i.dest = G(); i.src1 = G(); i.src2 = R() % 32; return true;
	default: break;
	}
	const IRMeta *m = GetIRMeta(i.op);
	bool load = i.op >= IROp::Load8 && i.op <= IROp::StoreVec4;
	if (load) {
		bool isF = i.op == IROp::LoadFloat || i.op == IROp::StoreFloat, isV = i.op == IROp::LoadVec4 || i.op == IROp::StoreVec4;
		i.dest = isF ? F() : isV ? V() : G();
		i.src1 = 10 + R() % 3;
		i.constant = (R() % 64) - 32;
		if (R() % 16 == 0) { i.src1 = 0; i.constant = DATA + R() % 128; }
		return true;
	}
	auto reg = [&](char t) { return t == 'F' ? F() : t == 'V' ? V() : G(); };
	if (i.op == IROp::FpCondFromReg) { i.dest = G(); return true; }
	i.dest = reg(m->types[0]);
	i.src1 = reg(m->types[1]);
	i.src2 = m->types[1] ? reg(m->types[2]) : 0;
	return true;
}
static bool NaN(u32 v) { return (v & 0x7FFFFFFF) > 0x7F800000; }
int main(int argc, char **argv) {
	InitIR();
	Memory::base = (u8 *)calloc(1, 0x0A000000);
	u8 *data = Memory::base + DATA;
	currentMIPS = &mipsr4k;
	int rounds = argc > 1 ? atoi(argv[1]) : 300, bad = 0, nans = 0;
	long blocks = 0, insts = 0;
	static u8 before[SIZE], want[SIZE];
	static MIPSState start, a, b;
	std::vector<u32> seen(256);
	bool intOnly = argc > 3;
	if (argc > 2) seed = atoi(argv[2]);
	for (int n = 0; n < rounds && bad < 6; n++) {
		arena.reserve(100000);
		// 24 blocks per module; some jump to another one.
		arena.clear();
		std::vector<WasmJitBlock> list;
		std::vector<int> at;
		for (int k = 0; k < 24; k++) {
			at.push_back((int)arena.size());
			arena.push_back(IRInst{ IROp::Downcount, {0}, 0, 0, 5 });
			bool written[2][256] = {};
			int len = n < 200 ? 1 + n / 60 : 1 + R() % 40;
			for (int j = 0; j < len;) {
				IRInst i;
				if (R() % 12 == 0) { IRInst c{ IROp::SetConst }; c.dest = 31; c.constant = 0x08804000 + (R() % 30) * 16; arena.push_back(c); j++; continue; }
				if (!Make(i)) continue;
				if (intOnly) {
					const char *t = GetIRMeta(i.op)->types;
					bool fl = false;
					for (int q = 0; q < 4 && t[q]; q++) fl = fl || t[q] == 'F' || t[q] == 'V' || t[q] == '2';
					if (fl) continue;
				}
				// Temporaries live inside a block: only read them once written.
				const IRMeta *m = GetIRMeta(i.op);
				bool readsDest = (m->flags & (IRFLAG_SRC3 | IRFLAG_SRC3DST)) || i.op == IROp::OptAddConst || i.op == IROp::OptAndConst || i.op == IROp::OptOrConst || i.op == IROp::FpCondFromReg;
				auto vec = [&](int slot) { char t = m->types[slot]; return t == 'V' || t == 'F' || t == '2'; };
				auto unset = [&](u8 r, int slot) { return r >= 192 && r < 224 && !written[vec(slot)][r]; };
				if (unset(i.src1, 1) || unset(i.src2, 2) || (readsDest && unset(i.dest, 0))) continue;
				if (i.dest >= 192 && (m->types[0] == 'G' || vec(0)) && !(m->flags & IRFLAG_SRC3)) for (int w = 0; w < (m->types[0] == 'V' ? 4 : 1); w++) written[vec(0)][i.dest + w] = true;
				if (i.op >= IROp::ExitToConstIfEq && i.op <= IROp::ExitToConstIfLeZ) {
					i.src1 = 1 + R() % 9; i.src2 = 1 + R() % 9; i.constant = 0x08804000 + (R() % 30) * 16;
				}
				arena.push_back(i);
				seen[(int)i.op]++;
				j++;
			}
			IRInst e{ IROp::ExitToConst };
			e.constant = 0x08804000 + (R() % 30) * 16;
			if (R() % 5 == 0) { e.op = IROp::ExitToReg; e.src1 = 31; e.constant = 0; }
			else if (R() % 6 == 0) { e.op = IROp::ExitToReg; e.src1 = 10 + R() % 3; }
			arena.push_back(e);
		}
		at.push_back((int)arena.size());
		for (int k = 0; k < 24; k++) {
			list.push_back(WasmJitBlock{ 0x08804000u + k * 16, (u32)at[k], arena.data() + at[k], at[k + 1] - at[k], 5 });
			*(u32 *)(Memory::base + 0x08804000 + k * 16) = MIPS_EMUHACK_OPCODE | at[k];
		}
		std::vector<u8> m = WasmJitGenerate(list);
		int f = WasmJitLink(m);
		if (!f) { printf("module %d refused\n", n); return 1; }
		WasmJitReset();
		for (int k = 0; k < 24; k++) {
			blocks++;
			for (u32 *w = (u32 *)&start; w < (u32 *)&start.nextPC; w++) *w = Value();
			start.r[0] = 0;
			start.r[31] = 0x08804000 + (R() % 30) * 16;
			for (int r = 10; r < 13; r++) start.r[r] = (DATA + 64 + (r - 10) * 40 + R() % 16) | (R() % 4 == 0 ? 0x40000000 : 0);
			start.fcr31 = R() % 4; start.fpcond = R() & 1; start.llBit = R() & 1;
			start.downcount = 5 + R() % 60;
			for (u32 j = 0; j < SIZE; j += 4) { u32 v = Value(); memcpy(before + j, &v, 4); }
			memcpy(data, before, SIZE);
			memcpy(&mipsr4k, &start, sizeof(MIPSState));
			// The interpreter, as the run loop does it.
			u32 pc = 0x08804000 + k * 16;
			mipsr4k.pc = pc;
			int steps = 0;
			do {
				u32 op = Memory::ReadUnchecked_U32(pc);
				if ((op & 0xFF000000) != MIPS_EMUHACK_OPCODE || (pc & 0xFFFFF000) != 0x08804000) break;
				pc = IRInterpret(&mipsr4k, &arena[op & 0xFFFFFF]);
				mipsr4k.pc = pc;
				steps++;
			} while (mipsr4k.downcount >= 0);
			memcpy(&a, &mipsr4k, sizeof(a)); memcpy(want, data, SIZE);
			memcpy(data, before, SIZE);
			memcpy(&mipsr4k, &start, sizeof(MIPSState));
			u32 pc2 = 0x08804000 + k * 16;
			mipsr4k.pc = pc2;
			do {
				u32 op = Memory::ReadUnchecked_U32(pc2);
				if ((op & 0xFF000000) != MIPS_EMUHACK_OPCODE || (pc2 & 0xFFFFF000) != 0x08804000) break;
				pc2 = ((WasmJitFunc)f)(&mipsr4k, (pc2 - 0x08804000) / 16);
				mipsr4k.pc = pc2;
			} while (mipsr4k.downcount >= 0);
			memcpy(&b, &mipsr4k, sizeof(b));
			insts += steps;
			int diff = -1, nan = 0;
			for (int w = 0; w < 256 && diff < 0; w++) {
				if ((w >= 192 && w < 208) || (w >= 224 && w < 240)) continue;  // temporaries
				u32 x = ((u32 *)&a)[w], y = ((u32 *)&b)[w];
				if (x != y) { if (NaN(x) && NaN(y)) nan++; else diff = w; }
			}
			bool mem = memcmp(want, data, SIZE) != 0;
			if (diff >= 0 || mem || pc != pc2) {
				// Find the first instruction after which they differ, always from the same state.
				memcpy(data, before, SIZE); memcpy(&mipsr4k, &start, sizeof(MIPSState));
				u32 p = 0x08804000 + k * 16;
				int verdict = 0;  // 1 only NaNs, 2 real
				for (int st = 0; st < steps && !verdict; st++) {
					static u8 m0[SIZE], m1[SIZE]; static MIPSState s0, s1;
					mipsr4k.pc = p; mipsr4k.downcount = 0;
					memcpy(m0, data, SIZE); memcpy(&s0, &mipsr4k, sizeof(s0));
					int blk = (p - 0x08804000) / 16, len = at[blk + 1] - at[blk];
					size_t mark = arena.size();
					std::vector<int> cut;
					for (int c = 1; c <= len; c++) {
						cut.push_back((int)arena.size());
						for (int q = 0; q < c; q++) { IRInst x = arena[at[blk] + q]; arena.push_back(x); }
						if (c < len) { IRInst e{ IROp::ExitToConst }; e.constant = 0x08000000; arena.push_back(e); }
					}
					cut.push_back((int)arena.size());
					std::vector<WasmJitBlock> parts;
					for (int c = 0; c < len; c++) parts.push_back(WasmJitBlock{ 0x08000000u - 4 * (c + 1), (u32)cut[c], arena.data() + cut[c], cut[c + 1] - cut[c], 5 });
					g_wasmJitKeepTemps = true;
					int g = WasmJitLink(WasmJitGenerate(parts));
					g_wasmJitKeepTemps = false;
					u32 q = 0;
					for (int c = 0; c < len && !verdict; c++) {
						memcpy(data, m0, SIZE); memcpy(&mipsr4k, &s0, sizeof(s0));
						q = IRInterpret(&mipsr4k, &arena[cut[c]]);
						memcpy(m1, data, SIZE); memcpy(&s1, &mipsr4k, sizeof(s1));
						memcpy(data, m0, SIZE); memcpy(&mipsr4k, &s0, sizeof(s0));
						u32 q2 = ((WasmJitFunc)g)(&mipsr4k, c);
						int at2 = -1;
						for (int w = 0; w < 256; w++) {
							u32 x = ((u32 *)&s1)[w], y = ((u32 *)&mipsr4k)[w];
							if (w == 241 || x == y) continue;
							if (w >= 32 && w < 240 && !(w >= 192 && w < 224) && NaN(x) && NaN(y)) { if (!verdict) verdict = 1; }
							else { verdict = 2; at2 = w; }
						}
						if (q != q2 || memcmp(m1, data, SIZE)) verdict = 2;
						if (verdict == 2) {
							char t[200]; DisassembleIR(t, 200, arena[at[blk] + c]);
							printf("round %d step %d after %d: %s  word %d %08x/%08x pc %08x/%08x\n", n, st, c, t, at2, at2 < 0 ? 0 : ((u32 *)&s1)[at2], at2 < 0 ? 0 : ((u32 *)&mipsr4k)[at2], q, q2);
							for (int j = 0; j < c; j++) { DisassembleIR(t, 200, arena[at[blk] + j]); printf("   %s\n", t); }
						}
					}
					memcpy(data, m1, SIZE); memcpy(&mipsr4k, &s1, sizeof(s1));
					arena.resize(mark);
					p = q;
				}
				if (verdict == 1) nans++;
				else { bad++; if (!verdict) printf("round %d block %d: word %d differs only when chained\n", n, k, diff); }
				WasmJitReset(); f = WasmJitLink(m); WasmJitReset();
				if (!verdict && bad <= 2) {
					for (int lim = 1; lim <= steps; lim++) {
						static u8 m1[SIZE]; static MIPSState s1; u32 p[2]; int path[64] = {}, np = 0;
						for (int who = 0; who < 2; who++) {
							memcpy(data, before, SIZE); memcpy(&mipsr4k, &start, sizeof(MIPSState));
							mipsr4k.downcount = 5 * lim - 1;
							u32 q = 0x08804000 + k * 16; mipsr4k.pc = q;
							do {
								u32 op = Memory::ReadUnchecked_U32(q);
								if ((op & 0xFF000000) != MIPS_EMUHACK_OPCODE || (q & 0xFFFFF000) != 0x08804000) break;
								if (!who && np < 64) path[np++] = (q - 0x08804000) / 16;
								q = who ? ((WasmJitFunc)f)(&mipsr4k, (q - 0x08804000) / 16) : IRInterpret(&mipsr4k, &arena[op & 0xFFFFFF]);
								mipsr4k.pc = q;
							} while (mipsr4k.downcount >= 0);
							p[who] = q;
							if (!who) { memcpy(m1, data, SIZE); memcpy(&s1, &mipsr4k, sizeof(s1)); }
						}
						bool any = p[0] != p[1] || memcmp(m1, data, SIZE);
						for (int w = 0; w < 256; w++) if (!(w >= 192 && w < 208) && !(w >= 224 && w < 240) && ((u32 *)&s1)[w] != ((u32 *)&mipsr4k)[w]) { any = true; printf("   word %d %08x/%08x\n", w, ((u32 *)&s1)[w], ((u32 *)&mipsr4k)[w]); }
						if (any) {
							printf("  limit %d of %d, start downcount %d, path", lim, steps, start.downcount); for (int z = 0; z < np; z++) printf(" %d", path[z]); printf("\n");
							for (int z = np > 1 ? np - 2 : 0; z < np; z++) for (int j = at[path[z]]; j < at[path[z] + 1]; j++) { char t[200]; DisassembleIR(t, 200, arena[j]); printf("     %s\n", t); }
							break;
						}
					}
				}
				if (bad >= 6) break;
			}
		}
	}
	int ops = 0;
	for (int i = 0; i < 256; i++) ops += seen[i] != 0;
	printf("%s: %ld runs, %ld blocks executed, %d kinds of instruction, %d NaN-only, %d differences\n", bad ? "FAIL" : "PASS", blocks, insts, ops, nans, bad);
	exit(bad != 0);
}
