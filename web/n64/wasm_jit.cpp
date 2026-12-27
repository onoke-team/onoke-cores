/* Translates MIPS code into WebAssembly, one function per region (blocks joined by constant jumps).
 *
 * Equivalence rules with the cached interpreter:
 *  - a region starts only where cp0.last_addr == pc (right after a jump), so each block adds a
 *    constant to COUNT when its jump runs;
 *  - anything that is not plain RDRAM or arithmetic leaves the region at that instruction and the
 *    interpreter runs it. Regions never call code that can switch fibers (Asyncify);
 *  - a jump inside the same page does not look at invalid_code, one to another page or through a
 *    register does, exactly like the _OUT variants. */
#include "wasm_jit.h"
#include <emscripten.h>
#include <string.h>
#include <stdlib.h>
#include <algorithm>
#include <map>
#include <unordered_map>
#include <vector>
extern "C" {
#include "device/device.h"
#include "device/rcp/mi/mi_controller.h"
#include "device/memory/memory.h"
#include "device/r4300/r4300_core.h"
#include "device/r4300/cached_interp.h"
#include "device/rdram/rdram.h"
#include "main/main.h"
extern struct device g_dev;
void gen_interrupt(struct r4300_core* r4300);
int wasm_jit_enabled = 1;
}
typedef uint8_t u8; typedef uint32_t u32; typedef uint64_t u64;
#define R4 (g_dev.r4300)
#define ADDR(x) ((u32)(uintptr_t)&(x))

EM_JS(int, wj_build, (const u8* p, int n, int rd, int rdd, int wr, int wrd, int slot), {
  try {
    const m = new WebAssembly.Module(HEAPU8.slice(p, p + n));
    const i = new WebAssembly.Instance(m, {e: {m: wasmMemory, a: wasmTable.get(rd), b: wasmTable.get(rdd), c: wasmTable.get(wr), d: wasmTable.get(wrd)}});
    if (!slot) slot = wasmTable.grow(1);
    wasmTable.set(slot, i.exports.f);
    return slot;
  } catch (e) { console.warn('[jit]', String(e)); return 0; }
});
EM_JS(void, wj_drop, (int slot), { wasmTable.set(slot, null); });

/* ---- memory outside the fast path ---- */
static u32 g_fail;
static bool plain(u32 a, int w) {
  if ((a & 0xc0000000u) != 0x80000000u) {
    a = w ? R4.cp0.tlb.LUT_w[a >> 12] : R4.cp0.tlb.LUT_r[a >> 12];
    if (!a) return false;
  }
  return (a & 0x1fffffff) < R4.rdram->dram_size;
}
extern "C" {
EMSCRIPTEN_KEEPALIVE u32 wj_read(u32 a) { u32 v = 0; g_fail = !plain(a, 0); if (!g_fail) r4300_read_aligned_word(&R4, a, &v); return v; }
EMSCRIPTEN_KEEPALIVE u64 wj_readd(u32 a) { uint64_t v = 0; g_fail = !plain(a, 0); if (!g_fail) r4300_read_aligned_dword(&R4, a, &v); return v; }
EMSCRIPTEN_KEEPALIVE u32 wj_write(u32 a, u32 v, u32 m) { if (!plain(a, 1)) return 1; r4300_write_aligned_word(&R4, a, v, m); return 0; }
EMSCRIPTEN_KEEPALIVE u32 wj_writed(u32 a, u64 v) { if (!plain(a, 1)) return 1; r4300_write_aligned_dword(&R4, a, v, ~UINT64_C(0)); return 0; }
}

/* ---- bytes ---- */
struct Buf {
  std::vector<u8> b;
  void op(u8 x) { b.push_back(x); }
  void u(u32 v) { do { u8 c = v & 127; v >>= 7; if (v) c |= 128; b.push_back(c); } while (v); }
  void s(int64_t v) { for (;;) { u8 c = v & 127; v >>= 7; if ((v == 0 && !(c & 64)) || (v == -1 && (c & 64))) { b.push_back(c); return; } b.push_back(c | 128); } }
  void add(const Buf& o) { b.insert(b.end(), o.b.begin(), o.b.end()); }
};
enum { I32 = 0x7f, I64 = 0x7e, F32 = 0x7d, F64 = 0x7c, VOID = 0x40 };

struct Block { u32 addr, branch; std::vector<u32> iw; bool cross; bool ret; int order; };
struct Region { u32 entry, fr; int slot; bool live, whole; std::vector<Block> blocks; };
static std::vector<Region*> regions;             /* index = id */
static std::unordered_map<u32, std::vector<int>> by_page, by_entry;
static std::unordered_map<u32, u32> inside;     /* block address -> local_addr of a live region that contains it */
static std::vector<int> free_slots;
enum : u32 { NOJIT = 0xffffffffu, BASE = 0x10000 };
#ifdef WJ_TRACE
static u32 HOT = 300, MAX_BLOCKS = 24, MAX_INSTS = 1500; static double t_build; static u32 n_build, n_revive, n_bytes;
#else
enum : u32 { HOT = 300, MAX_BLOCKS = 24, MAX_INSTS = 1500 };
#endif

static inline u32 op_(u32 i) { return i >> 26; }
static inline u32 rs_(u32 i) { return i >> 21 & 31; }
static inline u32 rt_(u32 i) { return i >> 16 & 31; }
static inline u32 rd_(u32 i) { return i >> 11 & 31; }
static inline u32 sa_(u32 i) { return i >> 6 & 31; }
static inline int32_t im_(u32 i) { return (int16_t)i; }

enum Kind { K_BAD, K_OP, K_FPU, K_JUMP };
static Kind kind(u32 i) {
  u32 o = op_(i), f = i & 63;
  switch (o) {
  case 0:
    switch (f) {
    case 0: case 2: case 3: case 4: case 6: case 7: case 16: case 17: case 18: case 19: case 20: case 22: case 23:
    case 24: case 25: case 26: case 27: case 30: case 31: case 32: case 33: case 34: case 35: case 36: case 37: case 38: case 39:
    case 42: case 43: case 44: case 45: case 46: case 47: case 56: case 58: case 59: case 60: case 62: case 63: case 15: return K_OP;
    case 8: return K_JUMP;
    case 9: return rs_(i) == rd_(i) ? K_BAD : K_JUMP;
    } return K_BAD;
  case 1: { u32 t = rt_(i); return t < 4 || (t >= 16 && t < 20 && rs_(i) != 31) ? K_JUMP : K_BAD; }
  case 2: case 3: case 4: case 5: case 6: case 7: case 20: case 21: case 22: case 23: return K_JUMP;
  case 8: case 9: case 10: case 11: case 12: case 13: case 14: case 15: case 24: case 25: return K_OP;
  case 32: case 33: case 34: case 35: case 36: case 37: case 38: case 39: case 40: case 41: case 42: case 43: case 46: case 47: case 55: case 63: return K_OP;
  case 49: case 53: case 57: case 61: return K_FPU;
  case 16: /* MFC0 of registers that are plain storage */
    if (rs_(i) == 0) { u32 r = rd_(i); if (r == 11 || r == 12 || r == 13 || r == 14 || r == 8 || r == 10) return K_OP; if (r == 9 && !R4.cp0.count_per_op_denom_pot) return K_OP; }
    if (rs_(i) == 4 && rt_(i)) { if (rd_(i) == 14) return K_OP; if (rd_(i) == 12 && !R4.cp0.count_per_op_denom_pot) return K_OP; }
    return K_BAD;
  case 17: {
    u32 r = rs_(i);
    if (r == 0 || r == 1 || r == 2 || r == 4 || r == 5 || r == 6) return K_FPU;
    if (r == 8) return rt_(i) < 4 ? K_JUMP : K_BAD;
    if (r == 16 || r == 17) { if (f <= 15 || f >= 48) return K_FPU; if (f == 36 || f == 37) return K_FPU; if (f == 32) return r == 17 ? K_FPU : K_BAD; if (f == 33) return r == 16 ? K_FPU : K_BAD; return K_BAD; }
    if (r == 20 || r == 21) return f == 32 || f == 33 ? K_FPU : K_BAD;
    return K_BAD; }
  }
  return K_BAD;
}
static bool likely(u32 i) { u32 o = op_(i); return (o >= 20 && o <= 23) || (o == 1 && (rt_(i) & 2)) || (o == 17 && (rt_(i) & 2)); }
static bool target_of(u32 i, u32 pc, u32* t) {
  u32 o = op_(i);
  if (o == 0) return false;
  *t = o == 2 || o == 3 ? ((i & 0x3ffffff) << 2) | ((pc + 4) & 0xf0000000u) : pc + 4 + im_(i) * 4;
  return true;
}
static bool always(u32 i) { u32 o = op_(i); return o == 0 || o == 2 || o == 3 || ((o == 4 || o == 20) && rs_(i) == rt_(i)) || (o == 1 && (rt_(i) & 1) && !rs_(i)); }
static int link_of(u32 i) { u32 o = op_(i); if (o == 3) return 31; if (o == 0 && (i & 63) == 9) return rd_(i); if (o == 1 && rt_(i) >= 16) return 31; return 0; }

/* physical page (as KSEG0) of a virtual page, 0 if it is not mapped */
static u32 phys_page(u32 a) {
  if ((a & 0xc0000000u) == 0x80000000u) return a & ~0xfffu;
  return R4.cp0.tlb.LUT_r[a >> 12] & ~0xfffu;
}
static const u32* page_code(u32 a) {
  cached_interp& c = R4.cached_interp;
  if (c.invalid_code[a >> 12] || !c.blocks[a >> 12] || !c.blocks[a >> 12]->block) return nullptr;
  u32 p = phys_page(a); if (!p) return nullptr;
  p &= 0x1fffffff;
  if (p >= R4.rdram->dram_size) return nullptr;
  return (const u32*)R4.rdram->dram + p / 4;
}
/* the interpreter must know these words are code, so that a write to them invalidates the page */
static void mark(u32 a) {
  cached_interp& c = R4.cached_interp;
  precomp_block* b = c.blocks[a >> 12];
  void (*f)(void) = b->block[(a & 0xfff) / 4].ops;
  if (f == c.not_compiled || f == c.not_compiled2) c.recompile_block(&R4, page_code(a), b, a);
}

static bool scan(u32 a, Block& bl) {
  bl = Block{a, 0, {}, false, false, 0};
  const u32* code = page_code(a); if (!code) return false;
  for (u32 pc = a;; pc += 4) {
    if (pc != a && !(pc & 0xfff)) { if (!page_code(pc)) return !bl.iw.empty(); code = page_code(pc); bl.cross = true; }
    u32 i = code[(pc & 0xfff) / 4];
    Kind k = kind(i);
    if (k == K_BAD) return !bl.iw.empty();
    mark(pc);
    if (k == K_JUMP) {
      u32 t; if ((pc & 0xfff) == 0xffc) return !bl.iw.empty();
      u32 d = code[(pc & 0xfff) / 4 + 1]; Kind kd = kind(d);
      if (kd == K_BAD || kd == K_JUMP) return !bl.iw.empty();
      if (target_of(i, pc, &t) && t == pc && d == 0) return !bl.iw.empty();  /* idle loop */
      mark(pc + 4);
      bl.iw.push_back(i); bl.iw.push_back(d); bl.branch = pc; return true;
    }
    bl.iw.push_back(i);
    if (bl.iw.size() >= 400) return true;
  }
}

/* ---- translator ---- */
struct Gen {
  Buf c; Region* R; std::map<u32, int> index; int N, cur; int depth;  /* ifs open inside the block */
  bool self; u32 blk;
  int L[34]; bool wr[34]; std::vector<u8> types;
  int lf[32], ld[32]; bool vf[32], vd[32];
  int A, V, T, C64, NEXT, CYC, CYC0, RET, F, D, U64;
  bool fpu_ok, fr; u32 failpc; u32 readh, writeh, mask;
  int local(u8 t) { types.push_back(t); return (int)types.size(); /* 0 is the parameter: block to start at */ }
  void get(int l) { c.op(0x20); c.u(l); } void set(int l) { c.op(0x21); c.u(l); } void tee(int l) { c.op(0x22); c.u(l); }
  void i32c(int32_t v) { c.op(0x41); c.s(v); } void i64c(int64_t v) { c.op(0x42); c.s(v); }
  void mem(u8 o, u32 off, int al = 0) { c.op(o); c.u(al); c.u(off); }
  void ld32(u32 a) { i32c(0); mem(0x28, a, 2); }
  void iff(u8 t = VOID) { c.op(0x04); c.op(t); depth++; } void els() { c.op(0x05); } void end() { c.op(0x0b); depth--; }
  void br(int d) { c.op(0x0c); c.u(d); }
  int reg(int r) { if (L[r] < 0) L[r] = local(I64); return L[r]; }
  void g64(int r) { if (!r) i64c(0); else get(reg(r)); }
  void g32(int r) { if (!r) i32c(0); else { get(reg(r)); c.op(0xa7); } }
  void s64(int r) { wr[r] = true; set(reg(r)); }
  void s32(int r) { c.op(0xac); s64(r); }
  void exit_() { br(N - cur + (self ? 1 : 0) + depth); }
  void leave_mid(u32 pc) { i32c(0); i32c(blk); mem(0x36, ADDR(R4.cp0.last_addr), 2); i32c(pc); set(RET); exit_(); }
  /* FPU registers: written through to memory, reads remembered inside the block */
  int dn(int r) { return fr ? r : r & ~1; }
  u32 as(int r) { return (u32)(uintptr_t)R4.cp1.regs_simple[r]; }
  u32 ad(int r) { return (u32)(uintptr_t)R4.cp1.regs_double[r]; }
  void gf(int r) { if (vf[r]) { get(lf[r]); return; } if (lf[r] < 0) lf[r] = local(F32); i32c(0); mem(0x2a, as(r), 2); tee(lf[r]); if (depth == 0) vf[r] = true; }
  void gd(int r) { r = dn(r); if (vd[r]) { get(ld[r]); return; } if (ld[r] < 0) ld[r] = local(F64); i32c(0); mem(0x2b, ad(r), 3); tee(ld[r]); if (depth == 0) vd[r] = true; }
  void sf(int r) { if (lf[r] < 0) lf[r] = local(F32); set(lf[r]); i32c(0); get(lf[r]); mem(0x38, as(r), 2); vf[r] = true; vd[dn(r)] = false; }
  void sd(int r) { r = dn(r); if (ld[r] < 0) ld[r] = local(F64); set(ld[r]); i32c(0); get(ld[r]); mem(0x39, ad(r), 3); vd[r] = true; vf[r] = false; if (!fr) vf[r | 1] = false; }
  void need_fpu(u32 pc) {
    if (fpu_ok) return; fpu_ok = true;
    ld32(ADDR(R4.cp0.regs[CP0_STATUS_REG])); i32c(0x24000000); c.op(0x71); i32c(0x20000000 | (fr ? 0x04000000 : 0)); c.op(0x47);
    iff(); leave_mid(pc); end();
  }
  void addr(u32 i) { g32(rs_(i)); if (im_(i)) { i32c(im_(i)); c.op(0x6a); } set(A); }
  /* 1 when A is ordinary RDRAM without a framebuffer watcher */
  void fast(bool w) {
    get(A); i32c(mask); c.op(0x71); i32c((int32_t)0x80000000); c.op(0x46);
    get(A); i32c(16); c.op(0x76); i32c(0x1fff); c.op(0x71); i32c(12); c.op(0x6c);
    mem(0x28, ADDR(g_dev.mem.handlers) + (w ? offsetof(mem_handler, write32) : offsetof(mem_handler, read32)), 2);
    i32c(w ? writeh : readh); c.op(0x46); c.op(0x71);
    if (w) {
      get(A); i32c(12); c.op(0x76); mem(0x2d, ADDR(R4.cached_interp.invalid_code)); c.op(0x71);
      get(A); i32c(12); c.op(0x76); i32c(0x20000); c.op(0x73); mem(0x2d, ADDR(R4.cached_interp.invalid_code)); c.op(0x71);
    }
  }
  void phys(int x, u32 keep) { get(A); if (x) { i32c(x); c.op(0x73); } i32c(keep); c.op(0x71); }
  u32 ram() { return (u32)(uintptr_t)R4.rdram->dram; }
  void failed() { ld32(ADDR(g_fail)); iff(); leave_mid(failpc); end(); }
  void call(int f) { c.op(0x10); c.u(f); }
  void bsh() { get(A); i32c(3); c.op(0x71); i32c(3); c.op(0x73); i32c(3); c.op(0x74); }
  void hsh() { get(A); i32c(2); c.op(0x71); i32c(2); c.op(0x73); i32c(3); c.op(0x74); }
  /* leaves the value on the stack: i32 (i64 for doubles) */
  void load(int size, bool sx) {
    fast(false); iff(size == 8 ? I64 : I32);
    if (size == 1) { phys(3, 0x1fffffff); mem(sx ? 0x2c : 0x2d, ram()); }
    else if (size == 2) { phys(2, 0x1ffffffe); mem(sx ? 0x2e : 0x2f, ram()); }
    else if (size == 4) { phys(0, 0x1ffffffc); mem(0x28, ram()); }
    else { phys(0, 0x1ffffffc); mem(0x29, ram()); i64c(32); c.op(0x89); }
    els(); get(A); call(size == 8 ? 1 : 0);
    if (size == 8) set(U64); else set(V);
    failed();
    if (size == 8) get(U64); else get(V);
    if (size == 1) { bsh(); c.op(0x76); if (sx) c.op(0xc0); else { i32c(255); c.op(0x71); } }
    if (size == 2) { hsh(); c.op(0x76); if (sx) c.op(0xc1); else { i32c(65535); c.op(0x71); } }
    end();
  }
  /* value in V (U64 for doubles) */
  void store(int size) {
    fast(true); iff();
    if (size == 1) { phys(3, 0x1fffffff); get(V); mem(0x3a, ram()); }
    else if (size == 2) { phys(2, 0x1ffffffe); get(V); mem(0x3b, ram()); }
    else if (size == 4) { phys(0, 0x1ffffffc); get(V); mem(0x36, ram()); }
    else { phys(0, 0x1ffffffc); get(U64); i64c(32); c.op(0x89); mem(0x37, ram()); }
    els();
    get(A);
    if (size == 8) { get(U64); call(3); }
    else {
      get(V); if (size == 1) { bsh(); c.op(0x74); } if (size == 2) { hsh(); c.op(0x74); }
      if (size == 4) i32c(-1); else { i32c(size == 1 ? 255 : 65535); if (size == 1) bsh(); else hsh(); c.op(0x74); }
      call(2);
    }
    iff(); leave_mid(failpc); end();
    end();
  }
  void inst(u32 i, u32 pc) {
    u32 o = op_(i), s = rs_(i), t = rt_(i), d = rd_(i), a = sa_(i), f = i & 63; int32_t im = im_(i);
    auto bin64 = [&](u8 x) { g64(s); g64(t); c.op(x); s64(d); };
    auto bin32 = [&](u8 x) { g32(s); g32(t); c.op(x); s32(d); };
    switch (o) {
    case 0:
      if (!d && !(f >= 24 && f <= 31) && f != 17 && f != 19) return;
      switch (f) {
      case 15: return;
      case 0: g32(t); i32c(a); c.op(0x74); s32(d); return;
      case 2: g32(t); i32c(a); c.op(0x76); s32(d); return;
      case 3: g64(t); i64c(a); c.op(0x87); c.op(0xa7); s32(d); return;
      case 4: g32(t); g32(s); c.op(0x74); s32(d); return;
      case 6: g32(t); g32(s); c.op(0x76); s32(d); return;
      case 7: g64(t); g64(s); i64c(31); c.op(0x83); c.op(0x87); c.op(0xa7); s32(d); return;
      case 16: get(reg(32)); s64(d); return;
      case 17: g64(s); s64(32); return;
      case 18: get(reg(33)); s64(d); return;
      case 19: g64(s); s64(33); return;
      case 20: g64(t); g64(s); c.op(0x86); s64(d); return;
      case 22: g64(t); g64(s); c.op(0x88); s64(d); return;
      case 23: g64(t); g64(s); c.op(0x87); s64(d); return;
      case 24: case 25: {
        u8 x = f == 24 ? 0xac : 0xad; g32(s); c.op(x); g32(t); c.op(x); c.op(0x7e); tee(C64); i64c(32); c.op(0x87); s64(32);
        get(C64); c.op(0xa7); s32(33); return; }
      case 26: case 27: {
        g32(t); iff();
        if (f == 26) { g32(s); c.op(0xac); g32(t); c.op(0xac); c.op(0x7f); c.op(0xa7); set(V); g32(s); c.op(0xac); g32(t); c.op(0xac); c.op(0x81); c.op(0xa7); set(T); }
        else { g32(s); g32(t); c.op(0x6e); set(V); g32(s); g32(t); c.op(0x70); set(T); }
        els(); g32(s); set(T); if (f == 26) { i32c(1); i32c(-1); g32(s); i32c(0); c.op(0x48); c.op(0x1b); } else i32c(-1); set(V);
        end(); get(V); s32(33); get(T); s32(32); return; }
      case 30: case 31: {
        g64(s); set(U64); g64(t); set(C64);
        wr[32] = wr[33] = true; int hi = reg(32), lo = reg(33);
        get(C64); c.op(0x50); iff();
        if (f == 30) { i64c(1); i64c(-1); get(U64); i64c(0); c.op(0x53); c.op(0x1b); } else i64c(-1);
        set(lo); get(U64); set(hi);
        els();
        if (f == 30) { get(C64); i64c(-1); c.op(0x51); iff(); i64c(0); get(U64); c.op(0x7d); set(lo); i64c(0); set(hi); els(); }
        get(U64); get(C64); c.op(f == 30 ? 0x7f : 0x80); set(lo); get(U64); get(C64); c.op(f == 30 ? 0x81 : 0x82); set(hi);
        if (f == 30) end();
        end(); return; }
      case 32: case 33: if (!t) { g32(s); s32(d); return; } bin32(0x6a); return;
      case 34: case 35: bin32(0x6b); return;
      case 36: bin64(0x83); return;
      case 37: if (!t) { g64(s); s64(d); return; } if (!s) { g64(t); s64(d); return; } bin64(0x84); return;
      case 38: bin64(0x85); return;
      case 39: g64(s); g64(t); c.op(0x84); i64c(-1); c.op(0x85); s64(d); return;
      case 42: g64(s); g64(t); c.op(0x53); c.op(0xad); s64(d); return;
      case 43: g64(s); g64(t); c.op(0x54); c.op(0xad); s64(d); return;
      case 44: case 45: bin64(0x7c); return;
      case 46: case 47: bin64(0x7d); return;
      case 56: case 60: g64(t); i64c(a + (f == 60 ? 32 : 0)); c.op(0x86); s64(d); return;
      case 58: case 62: g64(t); i64c(a + (f == 62 ? 32 : 0)); c.op(0x88); s64(d); return;
      case 59: case 63: g64(t); i64c(a + (f == 63 ? 32 : 0)); c.op(0x87); s64(d); return;
      } return;
    case 8: case 9: if (!t) return; if (!s) { i64c(im); s64(t); return; } g32(s); i32c(im); c.op(0x6a); s32(t); return;
    case 24: case 25: if (!t) return; g64(s); i64c(im); c.op(0x7c); s64(t); return;
    case 10: if (!t) return; g64(s); i64c(im); c.op(0x53); c.op(0xad); s64(t); return;
    case 11: if (!t) return; g64(s); i64c(im); c.op(0x54); c.op(0xad); s64(t); return;
    case 12: if (!t) return; g64(s); i64c((uint16_t)im); c.op(0x83); s64(t); return;
    case 13: if (!t) return; g64(s); i64c((uint16_t)im); c.op(0x84); s64(t); return;
    case 14: if (!t) return; g64(s); i64c((uint16_t)im); c.op(0x85); s64(t); return;
    case 15: if (!t) return; i64c((int32_t)((u32)im << 16)); s64(t); return;
    case 16:
      if (!t) return;
      if (s == 4) {
        if (d == 12) { /* Status: only when it cannot raise an interrupt nor change the FPU */
          g32(t); i32c(~0x80000); c.op(0x71); set(V); ld32(ADDR(R4.cp0.regs[CP0_CAUSE_REG])); i32c(~0x400); c.op(0x71); set(T);
          get(V); ld32(ADDR(R4.cp0.regs[CP0_STATUS_REG])); c.op(0x73); i32c(0x24000000); c.op(0x71);
          get(V); get(T); c.op(0x71); i32c(0xff00); c.op(0x71); c.op(0x72);
          ld32(ADDR(R4.mi->regs[MI_INTR_REG])); ld32(ADDR(R4.mi->regs[MI_INTR_MASK_REG])); c.op(0x71); c.op(0x72);
          get(CYC); i32c(((pc + 4 - blk) >> 2) * R4.cp0.count_per_op); c.op(0x6a); i32c(0); c.op(0x4e); c.op(0x72);
          iff(); leave_mid(failpc); end();
          i32c(0); get(V); mem(0x36, ADDR(R4.cp0.regs[CP0_STATUS_REG]), 2); i32c(0); get(T); mem(0x36, ADDR(R4.cp0.regs[CP0_CAUSE_REG]), 2);
        }
        i32c(0); g32(t); c.op(0xac); mem(0x37, ADDR(R4.cp0.latch), 3);
        if (d == 12) { g64(t); i64c(~INT64_C(0x80000)); c.op(0x83); s64(t); }
        else { i32c(0); g32(t); mem(0x36, ADDR(R4.cp0.regs[d]), 2); }
        return;
      }
      if (d == 9) { ld32(ADDR(R4.cp0.regs[9])); get(CYC); c.op(0x6a); get(CYC0); c.op(0x6b); i32c(((pc - blk) >> 2) * R4.cp0.count_per_op); c.op(0x6a); s32(t); return; }
      ld32(ADDR(R4.cp0.regs[d])); s32(t); return;
    case 32: if (!t) return; addr(i); load(1, true); s32(t); return;
    case 36: if (!t) return; addr(i); load(1, false); s32(t); return;
    case 33: if (!t) return; addr(i); load(2, true); s32(t); return;
    case 37: if (!t) return; addr(i); load(2, false); s32(t); return;
    case 35: if (!t) return; addr(i); load(4, true); s32(t); return;
    case 39: if (!t) return; addr(i); load(4, false); c.op(0xad); s64(t); return;
    case 55: if (!t) return; addr(i); load(8, false); s64(t); return;
    case 34: case 38: {
      if (!t) return; addr(i); load(4, false); set(V);
      get(A); i32c(3); c.op(0x71); if (o == 38) { i32c(3); c.op(0x73); } i32c(3); c.op(0x74); set(T);
      g32(t);
      if (o == 34) { i32c(1); get(T); c.op(0x74); i32c(1); c.op(0x6b); c.op(0x71); get(V); get(T); c.op(0x74); }
      else { i32c(-1); get(T); c.op(0x76); i32c(-1); c.op(0x73); c.op(0x71); get(V); get(T); c.op(0x76); }
      c.op(0x72); s32(t); return; }
    case 40: addr(i); g32(t); set(V); store(1); return;
    case 41: addr(i); g32(t); set(V); store(2); return;
    case 43: addr(i); g32(t); set(V); store(4); return;
    case 63: addr(i); g64(t); set(U64); store(8); return;
    case 42: case 46: { /* value and mask in V, T */
      addr(i); get(A); i32c(3); c.op(0x71); if (o == 46) { i32c(3); c.op(0x73); } i32c(3); c.op(0x74); set(T);
      g32(t); get(T); c.op(o == 42 ? 0x76 : 0x74); set(V); i32c(-1); get(T); c.op(o == 42 ? 0x76 : 0x74); set(T);
      get(A); i32c(-4); c.op(0x71); set(A);
      fast(true); iff();
      phys(0, 0x1ffffffc); phys(0, 0x1ffffffc); mem(0x28, ram()); get(T); i32c(-1); c.op(0x73); c.op(0x71); get(V); get(T); c.op(0x71); c.op(0x72); mem(0x36, ram());
      els(); get(A); get(V); get(T); call(2); iff(); leave_mid(failpc); end(); end(); return; }
    case 47: return;
    case 49: addr(i); load(4, false); c.op(0xbe); sf(t); return;
    case 53: addr(i); load(8, false); c.op(0xbf); sd(t); return;
    case 57: addr(i); gf(t); c.op(0xbc); set(V); store(4); return;
    case 61: addr(i); gd(t); c.op(0xbd); set(U64); store(8); return;
    case 17: cop1(i); return;
    }
  }
  /* float on the stack -> integer like the C casts of the interpreter; m: 0 nearest 1 trunc 2 ceil 3 floor, -1 FCR31 */
  void toint(bool dbl, bool l, int m) {
    int x = dbl ? D : F; static const u8 rf[4] = {0x90, 0x8f, 0x8d, 0x8e}, rd[4] = {0x9e, 0x9d, 0x9b, 0x9c};
    const u8* r = dbl ? rd : rf; u8 ty = dbl ? F64 : F32;
    if (m >= 0) { if (m != 1) c.op(r[m]); set(x); }
    else {
      set(x); ld32(ADDR(R4.cp1.fcr31)); i32c(3); c.op(0x71); tee(T); c.op(0x45); iff(ty); get(x); c.op(r[0]);
      els(); get(T); i32c(1); c.op(0x46); iff(ty); get(x); c.op(r[1]); els(); get(T); i32c(2); c.op(0x46); iff(ty); get(x); c.op(r[2]); els(); get(x); c.op(r[3]); end(); end(); end(); set(x);
    }
    get(x); c.op(dbl ? 0x99 : 0x8b);
    if (dbl) { double k = l ? 9223372036854775808.0 : 2147483648.0; c.op(0x44); u8 q[8]; memcpy(q, &k, 8); for (u8 z : q) c.op(z); c.op(0x63); }
    else { float k = l ? 9223372036854775808.0f : 2147483648.0f; c.op(0x43); u8 q[4]; memcpy(q, &k, 4); for (u8 z : q) c.op(z); c.op(0x5d); }
    iff(l ? I64 : I32); get(x); c.op(l ? (dbl ? 0xb0 : 0xae) : (dbl ? 0xaa : 0xa8)); els(); if (l) i64c(INT64_MIN); else i32c(INT32_MIN); end();
  }
  void cop1(u32 i) {
    u32 r = rs_(i), t = rt_(i), s = rd_(i), d = sa_(i), f = i & 63;
    switch (r) {
    case 0: if (!t) return; gf(s); c.op(0xbc); s32(t); return;
    case 1: if (!t) return; gd(s); c.op(0xbd); s64(t); return;
    case 2: if (!t) return; if (s == 31) { ld32(ADDR(R4.cp1.fcr31)); s32(t); } else if (s == 0) { ld32(ADDR(R4.cp1.fcr0)); s32(t); } return;
    case 4: g32(t); c.op(0xbe); sf(s); return;
    case 5: g64(t); c.op(0xbf); sd(s); return;
    case 6: if (s == 31) { i32c(0); g32(t); mem(0x36, ADDR(R4.cp1.fcr31), 2); } return; /* rounding_mode is only for the x86 recompiler */
    case 20: gf(s); c.op(0xbc); c.op(f == 32 ? 0xb2 : 0xb7); if (f == 32) sf(d); else sd(d); return;
    case 21: gd(s); c.op(0xbd); c.op(f == 32 ? 0xb4 : 0xb9); if (f == 32) sf(d); else sd(d); return;
    }
    bool D_ = r == 17; auto g = [&](u32 x) { if (D_) gd(x); else gf(x); }; auto w = [&]() { if (D_) sd(d); else sf(d); };
    static const u8 bf[4] = {0x92, 0x93, 0x94, 0x95}, bd[4] = {0xa0, 0xa1, 0xa2, 0xa3};
    if (f < 4) { g(s); g(t); c.op(D_ ? bd[f] : bf[f]); w(); return; }
    if (f == 4) { g(s); c.op(D_ ? 0x9f : 0x91); w(); return; }
    if (f == 5) { g(s); c.op(D_ ? 0x99 : 0x8b); w(); return; }
    if (f == 6) { g(s); w(); return; }
    if (f == 7) { g(s); c.op(D_ ? 0x9a : 0x8c); w(); return; }
    if (f >= 8 && f <= 15) { bool l = f < 12; g(s); toint(D_, l, f & 3); if (l) { c.op(0xbf); sd(d); } else { c.op(0xbe); sf(d); } return; }
    if (f == 32) { gd(s); c.op(0xb6); sf(d); return; }
    if (f == 33) { gf(s); c.op(0xbb); sd(d); return; }
    if (f == 36 || f == 37) { bool l = f == 37; g(s); toint(D_, l, -1); if (l) { c.op(0xbf); sd(d); } else { c.op(0xbe); sf(d); } return; }
    if (f >= 48) {
      u32 k = f & 7; int e = D_ ? 6 : 0; i32c(0);
      ld32(ADDR(R4.cp1.fcr31)); i32c(~0x800000); c.op(0x71);
      if (k == 0) i32c(0);
      else if (k == 1) { g(s); g(s); c.op(0x5c + e); g(t); g(t); c.op(0x5c + e); c.op(0x72); }
      else { g(s); g(t); static const u8 q[8] = {0, 0, 0x5b, 0, 0x5d, 0x60, 0x5f, 0x5e}; /* eq, ueq, olt, !ge, ole, !gt */
        if (k == 3) { c.op(0x5b + e); g(s); g(s); c.op(0x5c + e); c.op(0x72); g(t); g(t); c.op(0x5c + e); c.op(0x72); }
        else { c.op(q[k] + e); if (k == 5 || k == 7) c.op(0x45); } }
      i32c(23); c.op(0x74); c.op(0x72); mem(0x36, ADDR(R4.cp1.fcr31), 2);
    }
  }
  void check_page(u32 t) { /* leaves nonzero if the page of t must be set up again */
    u32 inv = ADDR(R4.cached_interp.invalid_code); i32c(0); mem(0x2d, inv + (t >> 12));
    u32 p = phys_page(t); if ((t & 0xc0000000u) != 0x80000000u) { i32c(0); mem(0x2d, inv + (p >> 12)); c.op(0x72); }
    i32c(0); mem(0x2d, inv + ((p ^ 0x20000000) >> 12)); c.op(0x72);
  }
  void to(int j) {
    int base = depth + (self ? 1 : 0);
    if (j == cur && self) br(depth);
    else if (j > cur) br(base + j - cur - 1);
    else { i32c(j); set(NEXT); br(base + N - 1 - cur); }
  }
  void go(u32 t, u32 from) {
    get(CYC); i32c(0); c.op(0x4e); auto it = index.find(t);
    if (it == index.end()) { c.op(0x1a); i32c(t | 1); set(RET); exit_(); return; }
    if ((t ^ from) >> 12) { check_page(t); c.op(0x72); }
    iff(); i32c(t | 1); set(RET); exit_(); end();
    to(it->second);
  }
  void block(Block& b) {
    blk = b.addr; fpu_ok = false; memset(vf, 0, sizeof vf); memset(vd, 0, sizeof vd); depth = 0;
    size_t n = b.iw.size() - (b.branch ? 2 : 0); u32 pc = b.addr;
    for (size_t k = 0; k < n; k++, pc += 4) {
      if (k && !(pc & 0xfff)) { check_page(pc); iff(); i32c(0); i32c(blk); mem(0x36, ADDR(R4.cp0.last_addr), 2); i32c(pc | 2); set(RET); exit_(); end(); }
      failpc = pc; if (kind(b.iw[k]) == K_FPU) need_fpu(pc); inst(b.iw[k], pc);
    }
    if (!b.branch) { if (!(pc & 0xfff)) { i32c(0); i32c(blk); mem(0x36, ADDR(R4.cp0.last_addr), 2); i32c(pc | 2); set(RET); exit_(); } else leave_mid(pc); return; }
    if (!(pc & 0xfff) && n) { check_page(pc); iff(); i32c(0); i32c(blk); mem(0x36, ADDR(R4.cp0.last_addr), 2); i32c(pc | 2); set(RET); exit_(); end(); }
    u32 i = b.iw[n], ds = b.iw[n + 1], o = op_(i), s = rs_(i), t = rt_(i); failpc = pc;
    if (o == 17 || kind(ds) == K_FPU) need_fpu(pc);
    int cnd = -1, jr = -1; bool alw = always(i);
    if (o == 0) { jr = NEXT + 1; g32(s); set(jr); }
    else if (!alw) {
      cnd = NEXT + 2;
      if (o == 17) { ld32(ADDR(R4.cp1.fcr31)); i32c(23); c.op(0x76); i32c(1); c.op(0x71); if (!(t & 1)) c.op(0x45); }
      else if (o == 1) { g64(s); i64c(0); c.op((t & 1) ? 0x59 : 0x53); }
      else switch (o & 3) {
        case 0: g64(s); g64(t); c.op(0x51); break; case 1: g64(s); g64(t); c.op(0x52); break;
        case 2: g64(s); i64c(0); c.op(0x57); break; default: g64(s); i64c(0); c.op(0x55); }
      set(cnd);
    }
    int lk = link_of(i); if (lk) { i64c((int32_t)(pc + 8)); s64(lk); }
    u32 count = ((pc + 8 - blk) >> 2) * R4.cp0.count_per_op; u32 dp = R4.cp0.count_per_op_denom_pot; if (dp) count = (count + (1u << dp) - 1) >> dp;
    auto tick = [&]() { get(CYC); i32c(count); c.op(0x6a); set(CYC); };
    if (o == 0) {
      inst(ds, pc + 4); tick();
      get(CYC); i32c(0); c.op(0x48); iff();
      int tried = 0;
      for (auto& q : R->blocks) if (q.ret && tried++ < 12) { get(jr); i32c(q.addr); c.op(0x46); iff(); check_page(q.addr); c.op(0x45); iff(); to(index[q.addr]); end(); end(); }
      end();
      get(jr); i32c(-4); c.op(0x71); i32c(1); c.op(0x72); set(RET); exit_(); return;
    }
    u32 tg; target_of(i, pc, &tg);
    if (alw) { inst(ds, pc + 4); tick(); go(tg, pc); return; }
    if (likely(i)) { get(cnd); iff(); inst(ds, pc + 4); tick(); go(tg, pc); end(); memset(vf, 0, sizeof vf); memset(vd, 0, sizeof vd); tick(); go(pc + 8, pc); return; }
    inst(ds, pc + 4); tick(); get(cnd); iff(); go(tg, pc); end(); go(pc + 8, pc);
  }
  bool make(Region* r) {
    R = r; N = (int)r->blocks.size(); fr = r->fr; for (int k = 0; k < N; k++) index[r->blocks[k].addr] = k;
    for (int k = 0; k < 34; k++) { L[k] = -1; wr[k] = false; } for (int k = 0; k < 32; k++) lf[k] = ld[k] = -1;
    A = local(I32); V = local(I32); T = local(I32); NEXT = local(I32); local(I32); local(I32); CYC = local(I32); CYC0 = local(I32); RET = local(I32);
    C64 = local(I64); U64 = local(I64); F = local(F32); D = local(F64);
    readh = (u32)(uintptr_t)&read_rdram_dram; writeh = (u32)(uintptr_t)&write_rdram_dram; mask = 0xdfffffffu & ~(R4.rdram->dram_size - 1);
    Buf body;
    for (cur = 0; cur < N; cur++) {
      Block& b = r->blocks[cur]; u32 t = 0; self = false;
      if (b.branch && target_of(b.iw[b.iw.size() - 2], b.branch, &t) && t == b.addr) self = true;
      c.op(0x0b); if (self) { c.op(0x03); c.op(VOID); }
      block(b); if (self) { c.op(0x0b); } c.op(0x00);
    }
    std::swap(body, c);
    Buf fn; Buf& save = fn;
    for (u8 ty : types) { save.u(1); save.op(ty); }
    Buf code; std::swap(code, c);
    c = Buf(); c.u((u32)types.size()); c.add(fn);
    for (int k = 1; k < 34; k++) if (L[k] >= 0) { i32c(0); mem(0x29, k == 32 ? ADDR(R4.hi) : k == 33 ? ADDR(R4.lo) : ADDR(R4.regs[k]), 3); set(L[k]); }
    ld32(ADDR(R4.cp0.cycle_count)); tee(CYC); set(CYC0); get(0); set(NEXT);
    c.op(0x02); c.op(VOID); c.op(0x03); c.op(VOID);
    for (int k = 0; k < N; k++) { c.op(0x02); c.op(VOID); }
    get(NEXT); c.op(0x0e); c.u(N - 1); for (int k = 0; k < N; k++) c.u(k);
    c.add(body); c.op(0x0b); c.op(0x0b);
    for (int k = 1; k < 34; k++) if (wr[k]) { i32c(0); get(L[k]); mem(0x37, k == 32 ? ADDR(R4.hi) : k == 33 ? ADDR(R4.lo) : ADDR(R4.regs[k]), 3); }
    i32c(0); get(CYC); mem(0x36, ADDR(R4.cp0.cycle_count), 2);
    i32c(0); ld32(ADDR(R4.cp0.regs[CP0_COUNT_REG])); get(CYC); get(CYC0); c.op(0x6b); c.op(0x6a); mem(0x36, ADDR(R4.cp0.regs[CP0_COUNT_REG]), 2);
    get(RET); c.op(0x0b);
    return true;
  }
  std::vector<u8> module() {
    Buf m; static const u8 h[8] = {0, 'a', 's', 'm', 1, 0, 0, 0}; for (u8 x : h) m.op(x);
    static const u8 ty[] = {1, 28, 5, 0x60, 0, 1, I32, 0x60, 1, I32, 1, I32, 0x60, 1, I32, 1, I64, 0x60, 3, I32, I32, I32, 1, I32, 0x60, 2, I32, I64, 1, I32}; for (u8 x : ty) m.op(x);
    static const u8 im[] = {2, 32, 5, 1, 'e', 1, 'm', 2, 0, 1, 1, 'e', 1, 'a', 0, 1, 1, 'e', 1, 'b', 0, 2, 1, 'e', 1, 'c', 0, 3, 1, 'e', 1, 'd', 0, 4}; for (u8 x : im) m.op(x);
    static const u8 fe[] = {3, 2, 1, 1, 7, 5, 1, 1, 'f', 0, 4}; for (u8 x : fe) m.op(x);
    Buf s; s.u(1); s.u((u32)c.b.size()); s.add(c); m.op(10); m.u((u32)s.b.size()); m.add(s); return m.b;
  }
};

/* ---- regions ---- */
static void kill(int id) {
  Region* r = regions[id]; if (!r || !r->live) return; r->live = false;
  u32 lo = BASE + (u32)id * 64;
  for (auto& x : r->blocks) {
    auto it = inside.find(x.addr); if (it != inside.end() && it->second - lo < 64) inside.erase(it);
    precomp_block* b = R4.cached_interp.blocks[x.addr >> 12]; if (!b || !b->block) continue;
    precomp_instr& p = b->block[(x.addr & 0xfff) / 4]; if (p.local_addr - lo < 64) p.local_addr = 0;
  }
}
static void pages(Region* r, std::vector<u32>& v) {
  for (auto& b : r->blocks) for (u32 p = b.addr >> 12; p <= (b.addr + (u32)b.iw.size() * 4 - 1) >> 12; p++) if (std::find(v.begin(), v.end(), p) == v.end()) v.push_back(p);
}
static u32 publish(int id) {
  std::vector<u32> v; pages(regions[id], v); regions[id]->live = true; for (u32 p : v) by_page[p].push_back(id);
  Region* r = regions[id]; u32 me = 0;
  for (size_t k = 0; k < r->blocks.size(); k++) {
    Block& b = r->blocks[k]; u32 code = BASE + (u32)id * 64 + (u32)k; if (b.addr == r->entry) me = code;
    /* blocks found late in a cut region leave it soon: they deserve their own */
    if (r->whole || b.order < (int)MAX_BLOCKS / 2) inside.emplace(b.addr, code);
  }
  return me;
}
static bool same(Region* r) {
  for (auto& b : r->blocks) for (size_t k = 0; k < b.iw.size(); k++) {
    u32 a = b.addr + (u32)k * 4; const u32* c = page_code(a); if (!c || c[(a & 0xfff) / 4] != b.iw[k]) return false;
  }
  for (auto& b : r->blocks) for (size_t k = 0; k < b.iw.size(); k++) mark(b.addr + (u32)k * 4);
  return true;
}
static u32 build(u32 entry) {
  u32 fr = (R4.cp0.regs[CP0_STATUS_REG] >> 26) & 1;
  auto in = inside.find(entry); if (in != inside.end() && regions[(in->second - BASE) / 64]->fr == fr) return in->second;
  auto& old = by_entry[entry];
  for (int id : old) if (!regions[id]->live && regions[id]->fr == fr && same(regions[id])) return publish(id);
  if (regions.size() > 6000 || old.size() > 32) { wasm_jit_clear(); return 0; }
  Region* r = new Region{entry, fr, 0, false, false, {}}; std::vector<std::pair<u32, bool>> q{{entry, false}}; std::map<u32, int> seen; u32 total = 0;
  size_t h = 0;
  for (; h < q.size() && r->blocks.size() < MAX_BLOCKS && total < MAX_INSTS; h++) {
    u32 a = q[h].first; auto it = seen.find(a);
    if (it != seen.end()) { if (q[h].second && it->second >= 0) r->blocks[it->second].ret = true; continue; }
    Block b; if (!scan(a, b)) { seen[a] = -1; if (!h) { delete r; return NOJIT; } continue; }
    b.ret = q[h].second; b.order = (int)r->blocks.size(); seen[a] = (int)r->blocks.size(); total += (int)b.iw.size(); r->blocks.push_back(b);
    if (!b.branch) continue;
    u32 i = b.iw[b.iw.size() - 2], t;
    if (target_of(i, b.branch, &t)) q.push_back({t, false});
    if (link_of(i)) q.push_back({b.branch + 8, true}); else if (!always(i)) q.push_back({b.branch + 8, false});
  }
  r->whole = h >= q.size();
  if (r->blocks.size() == 1 && r->blocks[0].iw.size() < 3 && !r->blocks[0].branch) { delete r; return NOJIT; }
  std::sort(r->blocks.begin(), r->blocks.end(), [](const Block& x, const Block& y) { return x.addr < y.addr; });
  Gen g; g.make(r); std::vector<u8> m = g.module();
#ifdef WJ_TRACE
  n_bytes += m.size();
#endif
  int slot = 0; if (!free_slots.empty()) { slot = free_slots.back(); free_slots.pop_back(); }
  r->slot = wj_build(m.data(), (int)m.size(), (int)(uintptr_t)&wj_read, (int)(uintptr_t)&wj_readd, (int)(uintptr_t)&wj_write, (int)(uintptr_t)&wj_writed, slot);
  if (!r->slot) { if (slot) free_slots.push_back(slot); delete r; return NOJIT; }
  regions.push_back(r); int id = (int)regions.size() - 1; by_entry[entry].push_back(id); return publish(id);
}
extern "C" void wasm_jit_page_reset(uint32_t page) {
  auto it = by_page.find(page); if (it == by_page.end()) return;
  std::vector<int> v; v.swap(it->second); for (int id : v) kill(id);
}
extern "C" void wasm_jit_clear(void) {
  for (size_t k = 0; k < regions.size(); k++) { kill((int)k); wj_drop(regions[k]->slot); free_slots.push_back(regions[k]->slot); delete regions[k]; }
  regions.clear(); by_page.clear(); by_entry.clear(); inside.clear();
}
#ifdef WJ_TRACE
static std::map<u32, u32> why; static std::map<u32, u32> where;
static void wj_note(u32 a) {
  const u32* c = page_code(a); if (!c) return; u32 i = c[(a & 0xfff) / 4]; bool m = kind(i) != K_BAD;
  u32 o = op_(i), k = m ? 1000 + o : o == 0 ? 100 + (i & 63) : o == 16 ? 200 + rs_(i) * 32 + rd_(i) : o; why[k]++; where[a]++;
}
#endif
extern "C" int wasm_jit_run(struct r4300_core* r4300) {
  bool ran = false;
  while (!r4300->stop) {
    precomp_instr* p = r4300->pc; u32 id = p->local_addr;
    /* the interpreter decodes past the end of a page: those copies are never reset */
    if ((p->addr ^ r4300->cached_interp.actual->start) >> 12) return 0;
    if (id < BASE) {
      if (++p->local_addr < HOT) return ran;
#ifdef WJ_TRACE
      double t0 = emscripten_get_now(); size_t was = regions.size(); id = build(p->addr); t_build += emscripten_get_now() - t0; if (regions.size() > was) n_build++; else if (id != NOJIT) n_revive++; 
#else
      id = build(p->addr);
#endif
      if (r4300->pc->local_addr < BASE) r4300->pc->local_addr = id;
      if (id < BASE) return ran;
    }
    if (id == NOJIT || r4300->skip_jump) return 0;
    u32 e = ((u32(*)(u32))(uintptr_t)regions[(id - BASE) / 64]->slot)((id - BASE) & 63); ran = true;
    u32 a = e & ~3u;
#ifdef WJ_TRACE
    if (!(e & 3)) wj_note(a);
#endif
    if (!(e & 3)) { precomp_block* b = r4300->cached_interp.blocks[a >> 12]; r4300->cached_interp.actual = b; r4300->pc = b->block + ((a & 0xfff) >> 2); return 0; }
    generic_jump_to(r4300, a);
    if (e & 2) return 0;
    r4300->cp0.last_addr = r4300->pc->addr;
    if (r4300->cp0.cycle_count >= 0) { gen_interrupt(r4300); if (r4300->cp0.last_addr != r4300->pc->addr) return 1; }
  }
  return 1;
}
#ifdef WJ_TRACE
#include <stdio.h>
#include <zlib.h>
extern "C" void wasm_jit_trace(void) {
  static int n = 0; if (!n) { HOT = EM_ASM_INT({ return (globalThis.__hot || (globalThis.parent || {}).__hot) || 300; }); MAX_BLOCKS = EM_ASM_INT({ return (globalThis.__mb || (globalThis.parent || {}).__mb) || 24; }); MAX_INSTS = EM_ASM_INT({ return (globalThis.__mi || (globalThis.parent || {}).__mi) || 1500; }); }
  if (!n) wasm_jit_enabled = !EM_ASM_INT({ return (globalThis.__nojit || (globalThis.parent || {}).__nojit) ? 1 : 0; });
  if (++n % 100) return;
  printf("[wj] vi %d ram %08lx regs %08lx count %08x regiones %d\n", n, crc32(0, (const u8*)R4.rdram->dram, R4.rdram->dram_size), crc32(0, (const u8*)R4.regs, 34 * 8), R4.cp0.regs[CP0_COUNT_REG], (int)regions.size());
  if (n % 1200 == 0) printf("[wj] compilar %.0f ms, %u nuevas, %u recuperadas, %u KB\n", t_build, n_build, n_revive, n_bytes >> 10);
  if (n % 1200 == 0) for (int q = 0; q < 2; q++) {
    std::vector<std::pair<u32, u32>> v; for (auto& x : q ? where : why) v.push_back({x.second, x.first}); std::sort(v.rbegin(), v.rend());
    char l[400]; int z = 0; for (size_t k = 0; k < v.size() && k < 8; k++) z += snprintf(l + z, sizeof l - z, q ? " %08x:%u" : " %u:%u", v[k].second, v[k].first); printf("[wj] %s%s\n", q ? "donde" : "motivo", l); }
}
extern "C" void wasm_jit_keys(unsigned* v) { /* repeatable input, by emulated time */
  static u32 polls = 0; if (!EM_ASM_INT({ return (globalThis.__keys || (globalThis.parent || {}).__keys) ? 1 : 0; })) return;
  u32 t = polls++ / 12, h = t * 2654435761u; h ^= h >> 15; h *= 2246822519u; h ^= h >> 13; u32 b = 0;
  if (t & 1) { switch (h % 6) { case 0: case 1: b = 0x0010; break; case 2: case 3: b = 0x0080; break; case 4: b = 0x0040; break; case 5: b = 0x2000; } }
  int x = (int)(h >> 8 & 127) - 64, y = (int)(h >> 16 & 127) - 30; *v = b | (x & 255) << 16 | (y & 255) << 24;
}
#endif
