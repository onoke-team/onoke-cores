/* Translates PlayStation code into WebAssembly, one function per region (blocks joined by constant jumps).
 *
 * The result must be the interpreter's to the cycle:
 *  - before each group of instructions (a cache line at most, one memory access at most, at its end) it is checked
 *    that no event comes before the last one starts. RM is what is left to the next event: J.base - timestamp;
 *  - code comes from the instruction cache. Each block compares what its cache lines hold with what was
 *    translated, so writes to RAM need no tracking and a miss costs what it costs in the interpreter;
 *  - ReadAbsorb (the cycles instructions do not take while a load completes) is worked out per segment:
 *    AB is what is left for register W, S the registers with something left besides W;
 *  - a load waiting in its delay slot is part of the block's key;
 *  - anything rare leaves the region right before the instruction, for the interpreter to run it. */
#include "psx.h"
#include "cpu.h"
#include "wasm_jit.h"
#include "../pgxp/pgxp_main.h"
#include <emscripten.h>
#include <string.h>
#include <algorithm>
#include <map>
#include <unordered_map>
#include <vector>
typedef uint8_t u8; typedef uint32_t u32; typedef int32_t i32;
#define ADDR(x) ((u32)(uintptr_t)&(x))
extern bool psx_gte_overclock;
extern MultiAccessSizeMem<2048 * 1024, uint32, false> *MainRAM;
/* what the translated code uses, all from one address: for each cache line id << 2 | first valid word of what it
 * holds (0: not known); the state J; and what each piece of code expects its line to hold */
enum { J_AT = 256, POOL_AT = J_AT + 64, POOL = 1 << 18 };
uint32_t wasm_jit_line[POOL_AT + POOL];
static uint32_t* const pool = wasm_jit_line + POOL_AT; static uint32_t pool_n;
bool wasm_jit_on = true;
unsigned PSX_GetDMACycleSteal(void);
int32_t PSX_NextVisibleEvent(void);

/* state shared with the translated code */
struct Shared { i32 rem, base, W, AB, S, LDW, LDV, LDA, pc, npc, bdbt, limit, c5, x, jr, cnd, code, skip, force; u32 slot, cmp; i32 seen; u8 ra[32]; };
#define J (*(Shared*)&wasm_jit_line[J_AT])
static_assert(sizeof(Shared) <= 256, "J");
enum { NONE = 0x20 };
struct Line { u32 at, addr, n, w[4]; u32 all[4], id; }; /* all: the four words when it was last filled, and the content's id */
struct Seg { u8 k, r, n, off, first[32]; u8* tab; };    /* k: 0 nothing left to absorb, 1 for register r, 2 for register W */
struct St { Seg g; int pend, pk; u32 T; };
/* what C++ needs to know of a point of the translated code, for everything that is seldom needed there */
struct Desc { St st; u32 pc, btg, bpc; u8 slot, jr, always, code, kind, fudge, n; Line* line; u32 iw[4]; };
/* cycles absorbed by the first n instructions of the segment */
static i32 absorbed_(const Seg& q, i32 AB, i32 W) { i32 m = q.k == 0 ? 0 : q.k == 1 ? std::min(q.first[q.r], q.n) : std::min(q.tab[W], q.n); return std::min(AB, m); }
static i32 now_(const Seg& q, i32 RM, i32 AB, i32 W) { return J.base - RM + q.n + q.off - absorbed_(q, AB, W); }

#ifdef WJ_TRACE
static bool impure; static int checking; static u32 n_checked;
#define IMPURE impure = true
extern int wasm_jit_dry;
#define DRY(q) if (wasm_jit_dry) return q;
int wasm_jit_ref; i32 wasm_jit_ref_ts; u32 wasm_jit_ref_pc, wasm_jit_ref_bdbt, wasm_jit_ref_ld;
#else
#define IMPURE
#define DRY(x)
#endif
/* a loop that only waits: once around leaves everything as it was, except for a word of memory that may count.
 * base/off: that word (base -1: none); step: what it changes each time; cmp: register it is compared with to give up */
struct Idle { std::vector<u32> path, fixed; int base = -1, step = 0, cmp = -1; i32 off = 0, dcmp = 0; };
static u32 idle_n, idle_cycles;
struct PSXJit {
  static PS_CPU* c;
  /* the next event the CPU can notice. ts: the time RM stands for, now or once it is reloaded */
  static void limit(i32 ts) {
    J.limit = PSX_NextVisibleEvent(); J.base = PS_CPU::IPCache || J.force ? ts - 1000 : J.limit; J.rem = J.base - ts;
    J.c5 = (i32)PSX_GetDMACycleSteal() + 5; J.seen = 0;
  }
  static u32 out(const Desc* d, int code) { J.code = code; return ADDR(*d); }
  /* reads that are not from RAM. The value goes to J.LDV; not 0 to leave */
  static u32 rd(u32 a, const Desc* d, i32 RM, i32 AB, i32 W) {
    u32 kind = d->kind, fudge = d->fudge; static const u8 al[] = {0, 0, 1, 1, 3}; if (a & al[kind]) return out(d, 1);
    a &= c->addr_mask[a >> 29]; J.rem = RM;
    if (a >= 0x1F800000 && a <= 0x1F8003FF) {
      a &= 0x3ff; J.x = J.LDA = 0;
      switch (kind) { case 0: J.LDV = (int8_t)ScratchRAM->Read<uint8>(a); break; case 1: J.LDV = ScratchRAM->Read<uint8>(a); break; case 2: J.LDV = (int16_t)ScratchRAM->Read<uint16>(a); break; case 3: J.LDV = ScratchRAM->Read<uint16>(a); break; default: J.LDV = ScratchRAM->Read<uint32>(a); }
      return 0;
    }
    IMPURE; DRY(out(d, 1)); i32 ts = now_(d->st.g, RM, AB, W) + fudge, l = ts, t0 = J.base - RM;
    switch (kind) { case 0: J.LDV = (int8_t)PSX_MemRead8(l, a); break; case 1: J.LDV = PSX_MemRead8(l, a); break; case 2: J.LDV = (int16_t)PSX_MemRead16(l, a); break; case 3: J.LDV = PSX_MemRead16(l, a); break; default: J.LDV = PSX_MemRead32(l, a); }
    J.LDA = l + 2 - ts; J.x = J.LDA + fudge; limit(t0); return 0;
  }
  /* writes that do not go to RAM. 0 done, 1 done and RM may be another, else leave */
  static u32 wr(u32 a, u32 v, const Desc* d, i32 RM, i32 AB, i32 W) {
    u32 size = d->kind; if (a & (size - 1)) return out(d, 1);
    a &= c->addr_mask[a >> 29];
    if (a >= 0x1F800000 && a <= 0x1F8003FF) { a &= 0x3ff; if (size == 1) ScratchRAM->Write<uint8>(a, v); else if (size == 2) ScratchRAM->Write<uint16>(a, v); else ScratchRAM->Write<uint32>(a, v); return 0; }
    IMPURE; DRY(out(d, 1)); i32 ts = now_(d->st.g, RM, AB, W), t0 = J.base - RM; if (size == 1) PSX_MemWrite8(ts, a, v); else if (size == 2) PSX_MemWrite16(ts, a, v); else PSX_MemWrite32(ts, a, v);
    if (a == 0xFFFE0130) J.force = 1; limit(t0); return 1;
  }
  /* before a group of instructions: events that come during it, or a cache line that is not what was translated.
   * All but the last one only touch registers, so events may go first. Not 0 to leave, after J.skip instructions */
  static u32 slow(const Desc* d, i32 RM, i32 AB, i32 W, i32 LDA);
  static u32 chk(Line* l, i32* cost);
  static void fix(const Desc* d);
  /* called each time around a waiting loop: the cycles of all the turns that fit before the next event */
  static u32 idle(const Idle* d, i32 RM, i32 AB, i32 W) {
    i32 ts = J.base - RM;
    static i32 ts0, AB0, W0, S0; static u8 ra0[32];
    if (J.base != J.limit) return 0;
    bool same = J.seen && AB == AB0 && W == W0 && J.S == S0 && !memcmp(ra0, J.ra, 32); i32 t = ts - ts0;
    ts0 = ts; AB0 = AB; W0 = W; S0 = J.S; memcpy(ra0, J.ra, 32); J.seen = 1;
    if (!same || t <= 0 || J.limit - 1 - ts < t) return 0;
    u32 n = (u32)(J.limit - 1 - ts) / (u32)t;
    if (d->base >= 0) {
      u32 a = J.slot; if (a & 3) return 0; u32* w;
      if (!(a & 0x5f800000)) { w = &MainRAM->data32[(a & 0x1fffff) >> 2]; for (u32 f : d->fixed) if (!(f & 0x5f800000) && (f & 0x1ffffc) == (a & 0x1ffffc)) return 0; }
      else if ((a & 0x7ffffc00) == 0x1f800000) { w = &ScratchRAM->data32[(a & 0x3ff) >> 2]; for (u32 f : d->fixed) if ((f & 0x7ffffc00) == 0x1f800000 && (f & 0x3fc) == (a & 0x3fc)) return 0; }
      else return 0;
      if (d->cmp >= 0) { u32 v = *w + d->dcmp, left = d->step < 0 ? v - J.cmp : J.cmp - v; if (left < n) n = left; }
      *w += n * d->step;
    }
    ts0 += n * t; idle_n++; idle_cycles += n * t; return n * t;
  }
  static u32 gop(u32 i) { return GTE_Instruction(i); }
  static u32 grd(u32 r) { return r & 32 ? GTE_ReadCR(r & 31) : GTE_ReadDR(r); }
  static void gwr(u32 r, u32 v) { if (r & 32) GTE_WriteCR(r & 31, v); else GTE_WriteDR(r, v); }
  static int enter(struct Region* r, u32 v); static i32 simple(PS_CPU* p, u32 i);
  static i32 run(PS_CPU* cpu, i32 ts, int* again); static void leave(PS_CPU* cpu);
#ifdef WJ_TRACE
  static u32 sum(PS_CPU* p, u32 s);
  static void check(PS_CPU* p, struct Region* r, u32 v, i32 ts);
#endif
};
PS_CPU* PSXJit::c;

EM_JS(int, wj_build, (const u8* p, int n, const int* fn, int slot), {
  try {
    const m = new WebAssembly.Module(HEAPU8.slice(p, p + n)), e = {m: wasmMemory};
    for (let k = 0; k < 7; k++) e['abcdefg'[k]] = wasmTable.get(HEAP32[(fn >> 2) + k]);
    const i = new WebAssembly.Instance(m, {e});
    if (!slot) slot = wasmTable.grow(1);
    wasmTable.set(slot, i.exports.f);
    return slot;
  } catch (e) { console.warn('[jit]', String(e)); return 0; }
});
EM_JS(void, wj_drop, (int slot), { wasmTable.set(slot, null); });

/* ---- instruction cache lines ---- */
struct Content { u32 a, w[4]; bool operator==(const Content& o) const { return !memcmp(this, &o, sizeof o); } };
struct ContentHash { size_t operator()(const Content& k) const { u32 h = k.a * 2654435761u; for (u32 x : k.w) { h ^= x; h *= 2654435761u; h ^= h >> 15; } return h; } };
static std::unordered_map<Content, u32, ContentHash> contents;
static struct { Content k; u32 id; } recent[4096];
static u32 next_content = 1;
static inline u32 word(u32 pc) { return MainRAM->data32[(pc & 0x1fffff) >> 2]; }
static u32 content_id(const Content& k) { /* k.a: address of the line. Words that are not valid in the cache are taken from RAM: nobody relies on them */
  auto& r = recent[(k.a >> 4 ^ k.a << 10) & 4095]; if (r.id && r.k == k) return r.id;
  auto it = contents.find(k); u32 id;
  if (it != contents.end()) id = it->second;
  else { if (contents.size() > 200000) contents.clear(); id = next_content++; contents[k] = id; } /* ids are never used twice */
  r.k = k; r.id = id; return id;
}
/* brings the state to right before the instruction of d, as the interpreter would have it */
void PSXJit::fix(const Desc* d) {
  if (d->kind == 100) { J.LDW = d->st.pend; J.pc = d->jr ? J.jr : d->pc; J.npc = J.pc + 4; J.bdbt = 0; return; } /* the end of a block */
  Seg q = d->st.g; if (J.code == 1) { if (q.n) q.n--; else q.off--; } /* the instruction did not happen */
  i32 a = absorbed_(q, J.AB, J.W); J.rem -= q.n + q.off - a;
  bool gone = q.k == 1 ? q.first[q.r] <= q.n : q.k == 2 ? q.tab[J.W] <= q.n : false; J.AB = gone ? 0 : J.AB - a;
  J.S &= ~d->st.T; J.LDW = d->st.pend; J.pc = d->pc;
  if (!d->slot) { J.npc = d->pc + 4; J.bdbt = 0; }
  else if (d->jr) { J.npc = J.jr; J.bdbt = 3; }
  else if (d->always || J.cnd) { J.npc = d->btg; J.bdbt = 3; }
  else { J.npc = d->bpc + 8; J.bdbt = 2; }
}
/* 0 the line holds the translated code, 1 it did not and has been filled, 2 leave, 3 leave: other code */
#ifdef WJ_TRACE
static u32 n_slow[8];
#define CNT(x) n_slow[x]++
#else
#define CNT(x)
#endif
u32 PSXJit::chk(Line* l, i32* cost) {
  u32 ix = (l->addr & 0xffc) >> 2, base = ix & ~3u, li = base >> 2; auto* ic = c->ICache; Content k; u32 la = l->addr & ~15u;
  if (wasm_jit_line[li] - pool[l->at] <= (ix & 3)) return 0;
  CNT(1); if (!wasm_jit_line[li]) CNT(2);
  if (ic[ix].TV == l->addr) {
    for (u32 n = 1; n < l->n; n++) if (ic[ix + n].TV != l->addr + n * 4) return 2;
    for (u32 n = 0; n < l->n; n++) if (ic[ix + n].Data != l->w[n]) return 3;
    if (!wasm_jit_line[li]) {
      u32 f = 0; while (ic[base + f].TV != la + f * 4) f++;
      for (u32 n = f; n < 4; n++) if (ic[base + n].TV != la + n * 4) return 0; /* odd pattern: look every time */
      k.a = la; for (u32 n = 0; n < 4; n++) k.w[n] = n < f ? word(la + n * 4) : ic[base + n].Data;
      wasm_jit_line[li] = content_id(k) << 2 | f;
    }
    pool[l->at] = wasm_jit_line[li] & ~3u; return 0;
  }
  if (!(PS_CPU::BIU & 0x800)) return 2;
  const u32* m = &MainRAM->data32[(la & 0x1fffff) >> 2]; u32 f = ix & 3;
  for (u32 n = 0; n < l->n; n++) if (m[f + n] != l->w[n]) return 3;
  *cost = 7 - f; CNT(3);
  for (u32 n = 0; n < 4; n++) { ic[base + n].TV = la | n << 2 | (n < f ? 2 : 0); if (n >= f) ic[base + n].Data = m[n]; }
  if (!l->id || memcmp(l->all, m, 16)) { k.a = la; for (u32 n = 0; n < 4; n++) k.w[n] = l->all[n] = m[n]; l->id = content_id(k); }
  pool[l->at] = l->id << 2; wasm_jit_line[li] = l->id << 2 | f; return 1;
}
/* registers an instruction that only works on registers waits for */
static u32 touches(u32 i) { u32 o = i >> 26, f = i & 63, t = i >> 16 & 31; return (1u << t | (o == 0 ? 1u << (i >> 11 & 31) : 0) | (o == 15 || (o == 0 && f < 4) ? 0 : 1u << (i >> 21 & 31))) & ~1u; }
u32 PSXJit::slow(const Desc* d, i32 RM, i32 AB, i32 W, i32 LDA) {
  const Seg& g = d->st.g; i32 t0 = J.base - RM, a = absorbed_(g, AB, W), ts = t0 + g.n + g.off - a, w = W;
  bool gone = g.k == 1 ? g.first[g.r] <= g.n : g.k == 2 ? g.tab[W] <= g.n : false; i32 ab = gone ? 0 : AB - a;
  J.rem = RM; J.AB = AB; J.W = W; CNT(0); if (d->line) CNT(4);
  for (u32 q = 0;; q++) {
    if (ts >= J.limit || PS_CPU::IPCache || J.force) {
      IMPURE; DRY((J.skip = 0, out(d, 4))); CNT(5);
      if (PS_CPU::IPCache || J.force || (ts >= PS_CPU::next_event_ts && !PSX_EventHandler(ts))) { J.skip = q; return out(d, 4); }
      limit(t0); if (PS_CPU::IPCache || ts >= J.limit) { J.skip = q; return out(d, 4); }
    }
    if (!q && d->line) {
      i32 cost = 0; u32 e = chk(d->line, &cost); if (e > 1) { J.skip = 0; return out(d, e); }
      if (e) { /* a miss forgets what there was to absorb */ t0 += cost - a; ts += cost; J.rem = J.base - t0; J.AB = J.W = 0; ab = w = 0; J.seen = 0; }
    }
    if (q + 1 >= d->n) return 0;
    if (ab) ab--; else ts++;
    if (touches(d->iw[q]) >> w & 1) ab = 0;
    if (!q && d->st.pend != NONE) { ab = LDA & 255; w = d->st.pend; }
  }
}
/* the interpreter's version of an instruction that only works on registers */
i32 PSXJit::simple(PS_CPU* p, u32 i) {
  u32 o = i >> 26, f = i & 63, a = p->GPR[i >> 21 & 31], b = p->GPR[i >> 16 & 31], v = 0, u = i & 0xffff, h = i >> 6 & 31; i32 m = (int16_t)i; int to = o ? i >> 16 & 31 : i >> 11 & 31;
  i32 t = 0; if (p->ReadAbsorb[p->ReadAbsorbWhich]) p->ReadAbsorb[p->ReadAbsorbWhich]--; else t = 1;
  for (u32 x = touches(i), k = 1; k < 32; k++) if (x >> k & 1) p->ReadAbsorb[k] = 0;
  if (!o) switch (f) {
    case 0: v = b << h; break; case 2: v = b >> h; break; case 3: v = (i32)b >> h; break; case 4: v = b << (a & 31); break; case 6: v = b >> (a & 31); break; case 7: v = (i32)b >> (a & 31); break;
    case 33: v = a + b; break; case 35: v = a - b; break; case 36: v = a & b; break; case 37: v = a | b; break; case 38: v = a ^ b; break; case 39: v = ~(a | b); break; case 42: v = (i32)a < (i32)b; break; case 43: v = a < b; break;
  } else switch (o) { case 9: v = a + m; break; case 10: v = (i32)a < m; break; case 11: v = a < (u32)m; break; case 12: v = a & u; break; case 13: v = a | u; break; case 14: v = a ^ u; break; case 15: v = u << 16; break; }
  if (p->BACKED_LDWhich != NONE) { u32 l = p->BACKED_LDWhich; p->GPR[l] = p->BACKED_LDValue; p->ReadAbsorb[l] = p->LDAbsorb; p->ReadAbsorbWhich |= l; p->BACKED_LDWhich = NONE; }
  if (to) p->GPR[to] = v; p->BACKED_PC = p->BACKED_new_PC; p->BACKED_new_PC += 4; return t;
}
void wasm_jit_lines_reset(void) { memset(wasm_jit_line, 0, 1024); }

/* ---- bytes ---- */
struct Buf {
  std::vector<u8> b;
  void op(u8 x) { b.push_back(x); }
  void u(u32 v) { do { u8 c = v & 127; v >>= 7; if (v) c |= 128; b.push_back(c); } while (v); }
  void s(int64_t v) { for (;;) { u8 c = v & 127; v >>= 7; if ((v == 0 && !(c & 64)) || (v == -1 && (c & 64))) { b.push_back(c); return; } b.push_back(c | 128); } }
  void add(const Buf& o) { b.insert(b.end(), o.b.begin(), o.b.end()); }
};
enum { I32 = 0x7f, I64 = 0x7e, VOID = 0x40 };
enum { ADD = 0x6a, SUB = 0x6b, AND = 0x71, OR = 0x72, XOR = 0x73, SHL = 0x74, SAR = 0x75, SHR = 0x76, EQZ = 0x45, EQ = 0x46, NE = 0x47, LTS = 0x48, LTU = 0x49, GTS = 0x4a, GTU = 0x4b, LES = 0x4c, LEU = 0x4d, GES = 0x4e, SEL = 0x1b };

static inline u32 op_(u32 i) { return i >> 26; }
static inline u32 rs_(u32 i) { return i >> 21 & 31; }
static inline u32 rt_(u32 i) { return i >> 16 & 31; }
static inline u32 rd_(u32 i) { return i >> 11 & 31; }
static inline u32 sa_(u32 i) { return i >> 6 & 31; }
static inline i32 im_(u32 i) { return (int16_t)i; }

/* key of a block: address and register of the load still in its delay slot */
static inline u32 key_(u32 pc, int pend) { return pend == NONE ? pc : pc | (u32)pend << 23; }
static inline u32 kpc(u32 k) { return k & 0x807fffff; }
static inline int kpend(u32 k) { u32 p = k >> 23 & 31; return p ? (int)p : (int)NONE; }
static inline bool in_ram(u32 pc) { return !(pc & 0x7f800000) && !(pc & 3); }

enum Kind { K_BAD, K_OP, K_LOAD, K_MFC, K_LWX, K_GTE, K_JUMP };
static Kind kind(u32 i) {
  u32 o = op_(i), f = i & 63;
  switch (o) {
  case 0:
    switch (f) {
    case 0: case 2: case 3: case 4: case 6: case 7: case 16: case 17: case 18: case 19: case 24: case 25: case 26: case 27:
    case 32: case 33: case 34: case 35: case 36: case 37: case 38: case 39: case 42: case 43: return K_OP;
    case 8: case 9: return K_JUMP;
    } return K_BAD;
  case 1: case 2: case 3: case 4: case 5: case 6: case 7: return K_JUMP;
  case 8: case 9: case 10: case 11: case 12: case 13: case 14: case 15: return K_OP;
  case 32: case 33: case 35: case 36: case 37: return rt_(i) ? K_LOAD : K_BAD;
  case 34: case 38: return rt_(i) ? K_LWX : K_BAD;
  case 40: case 41: case 42: case 43: case 46: return K_OP;
  case 16: { u32 d = rd_(i); return rs_(i) == 0 && rt_(i) && d >= 3 && d <= 15 && d != 4 && d != 10 ? K_MFC : K_BAD; }
  case 18: { u32 s = rs_(i); if (s == 0 || s == 2) return rt_(i) ? K_MFC : K_BAD; return s == 4 || s == 6 || s >= 16 ? K_GTE : K_BAD; }
  case 50: case 58: return K_GTE;
  }
  return K_BAD;
}
static bool gte(u32 i) { u32 o = op_(i); return o == 18 || o == 50 || o == 58; }
/* only works on registers, and always takes a cycle or nothing */
static bool plain(u32 i) { u32 o = op_(i), f = i & 63; return o ? o >= 9 && o <= 15 : f < 8 || f == 33 || f >= 35; }
static u32 gte_cost(u32 i) { static const u8 t[64] = {0,15,0,0,0,0,8,0,0,0,0,0,6,0,0,0,8,8,8,19,13,0,44,0,0,0,0,17,11,0,14,0,30,0,0,0,0,0,0,0,5,8,17,0,0,5,6,0,23,0,0,0,0,0,0,0,0,0,0,0,0,5,5,39}; u32 c = t[i & 63]; return c ? c : 44; }
/* the most cycles it can take, without what DMA steals from loads */
static u32 most(u32 i) {
  u32 o = op_(i);
  if ((o >= 32 && o <= 38) || o == 50) return o == 50 ? 7 + 44 : 8;
  if (o == 0 && ((i & 63) == 16 || (i & 63) == 18)) return 38;
  if (o == 18) return rs_(i) >= 16 ? 1 + 44 : 1 + 44;
  if (o == 58) return 1 + 44;
  return 1;
}
static bool loads(u32 i) { u32 o = op_(i); return (o >= 32 && o <= 38) || o == 50; }
static bool target_of(u32 i, u32 pc, u32* t) {
  u32 o = op_(i); if (o == 0) return false;
  *t = o == 2 || o == 3 ? ((i & 0x3ffffff) << 2) | ((pc + 4) & 0xf0000000u) : pc + 4 + im_(i) * 4; return true;
}
static bool always(u32 i) { u32 o = op_(i); return o == 0 || o == 2 || o == 3 || (o == 4 && rs_(i) == rt_(i)) || (o == 1 && (rt_(i) & 1) && !rs_(i)); }
static int link_of(u32 i) { u32 o = op_(i); if (o == 3) return 31; if (o == 0 && (i & 63) == 9) return rd_(i); if (o == 1 && (rt_(i) & 0x1e) == 16) return 31; return 0; }

struct Block { u32 most; u32 key; std::vector<u32> iw; bool branch, ret; int out; u32 out_kind; u32 hits = 0; }; /* out: load pending at the end */
struct Region { int checks = 0; u32 entry; int slot; bool live, gte; int stale; std::vector<Block> blocks; std::vector<Line*> lines; std::vector<u8*> tabs; std::vector<Desc*> descs; std::vector<Idle*> idles; };
static std::vector<Region*> regions;
static std::unordered_map<u32, u32> codes;      /* key -> times seen, NOJIT, or BASE + region * 64 + block */
static std::unordered_map<u32, std::vector<int>> by_entry;
static struct { u32 key, val; } quick[65536];
static std::vector<int> free_slots;
enum : u32 { NOJIT = 0xffffffffu, NEVER = 0xfffffffeu, BASE = 0x10000, };
#ifdef WJ_TRACE
static u32 HOT = 1500, MAX_BLOCKS = 32, MAX_INSTS = 400;
#else
enum : u32 { HOT = 1500, MAX_BLOCKS = 32, MAX_INSTS = 400 };
#endif
static inline u32 qi(u32 k) { return (k >> 2 ^ k >> 17) & 65535; }
static void put(u32 k, u32 v) { codes[k] = v; auto& q = quick[qi(k)]; q.key = k; q.val = v; }

/* can this instruction follow a load of `pend`? pk: 1 it was a load of this block, 2 anything else */
static bool fits(u32 i, int pend, int pk) {
  Kind k = kind(i); if (k == K_BAD) return false;
  if (pend != NONE && rt_(i) == (u32)pend) { if (k == K_MFC) return false; if (k == K_LOAD && pk != 1) return false; }
  return true;
}
static void after(u32 i, int& pend, int& pk) { Kind k = kind(i); if (k == K_LOAD || k == K_LWX) { pend = rt_(i); pk = 1; } else if (k == K_MFC) { pend = rt_(i); pk = 2; } else { pend = NONE; pk = 0; } }
static bool scan(u32 key, Block& bl) {
  bl = Block{0, key, {}, false, false, NONE, 0, 0}; u32 pc = kpc(key); int pend = kpend(key), pk = 2; u32 cost = 0;
  for (;; pc += 4) {
    if (!in_ram(pc + 4)) break;
    u32 i = word(pc); if (!fits(i, pend, pk)) break;
    if (kind(i) == K_JUMP) {
      u32 d = word(pc + 4); if (kind(d) == K_JUMP || !fits(d, NONE, 0)) break;
      if (op_(i) == 0 && (i & 63) == 9 && !rd_(i)) break;
      bl.iw.push_back(i); bl.iw.push_back(d); bl.branch = true; pend = NONE; after(d, pend, pk); break;
    }
    bl.iw.push_back(i); after(i, pend, pk); cost += most(i);
    if (bl.iw.size() >= 60 || cost > 260) break;
  }
  bl.out = pend; for (u32 i : bl.iw) bl.most += most(i); return !bl.iw.empty();
}

/* ---- waiting loops ---- */
struct Val { enum T : u8 { BAD, FIX, CONST, REG, CNT, VAR } t; int r; u32 k; }; /* CNT: the counter at the start of the turn + k; VAR: comes from it */
struct Finder {
  const std::map<u32, int>& index; const std::vector<Block>& bl; Idle d; int head, cond;
  struct Env { Val v[32]; Val pend; int pr; bool stored; int n; };
  Finder(const std::map<u32, int>& ix, const std::vector<Block>& b) : index(ix), bl(b) {}
  std::vector<std::pair<int, u32>> loaded; /* where the loop reads: register or -1 for a constant, offset */
  bool written[32];
  bool one(Env& e, u32 i) {
    u32 o = op_(i), rs = rs_(i), rt = rt_(i), rd = rd_(i), f = i & 63; Val a = e.v[rs], b = e.v[rt]; int p = e.pr; Val pv = e.pend; e.pr = 0;
    auto put = [&](u32 r, Val v) { if (p && (u32)p != r) e.v[p] = pv; else if (p && o >= 32) {} if (r) { e.v[r] = v; } };
    auto bad = [](const Val& x) { return x.t == Val::BAD; }; auto cnt = [](const Val& x) { return x.t == Val::CNT || x.t == Val::VAR; };
    Val fix{Val::FIX, 0, 0}, var{Val::VAR, 0, 0};
    if (o == 0) {
      bool shift = f == 0 || f == 2 || f == 3; if (!(shift || f == 4 || f == 6 || f == 7 || (f >= 33 && f != 34 && f <= 43))) return false;
      if (!rd) { put(0, fix); return true; }
      if (bad(b) || (!shift && bad(a))) return false;
      Val v = cnt(b) || (!shift && cnt(a)) ? var : fix; if ((f == 33 || f == 37) && !rt) v = a; else if ((f == 33 || f == 37) && !rs) v = b; put(rd, v); return true;
    }
    if (o >= 9 && o <= 14) {
      if (!rt) { put(0, fix); return true; } if (bad(a)) return false;
      Val v = cnt(a) ? var : fix; if (o == 9 && (a.t == Val::CONST || a.t == Val::REG || a.t == Val::CNT)) { v = a; v.k += im_(i); } if (o == 13 && a.t == Val::CONST) { v = a; v.k |= i & 0xffff; } put(rt, v); return true;
    }
    if (o == 15) { put(rt, Val{Val::CONST, 0, i << 16}); return true; }
    if (o == 35 || o == 32 || o == 33 || o == 36 || o == 37) {
      if (a.t != Val::CONST && a.t != Val::REG && a.t != Val::FIX) return false;
      Val v = fix; u32 at = a.k + im_(i);
      if (d.base >= 0) { if (a.t == Val::FIX) return false; if (a.t == Val::REG && a.r != d.base) return false;
        if (a.t == Val::REG && (at & ~3u) == ((u32)d.off & ~3u)) { if (o != 35 || at != (u32)d.off) return false; v = Val{Val::CNT, 0, e.stored ? (u32)d.step : 0}; }
        else if (a.t == Val::CONST) d.fixed.push_back(at); }
      if (p && (u32)p != rt) e.v[p] = pv; e.pend = v; e.pr = rt; return true;
    }
    if (o == 43) {
      if (d.base < 0 || e.stored || a.t != Val::REG || a.r != d.base || a.k + im_(i) != (u32)d.off || b.t != Val::CNT) return false;
      d.step = (i32)b.k; e.stored = true; put(0, fix); return d.step == 1 || d.step == -1;
    }
    return false;
  }
  bool walk(int b, Env e) {
    const Block& k = bl[b]; if ((e.n += (int)k.iw.size()) > 40 || d.path.size() > 8) return false;
    if (std::find(d.path.begin(), d.path.end(), (u32)b) != d.path.end()) return false; d.path.push_back(b); size_t np = d.path.size(), nf = d.fixed.size();
    size_t n = k.iw.size(), body = k.branch ? n - 2 : n; for (size_t q = 0; q < body; q++) if (!one(e, k.iw[q])) return false;
    u32 pc = kpc(k.key) + (u32)n * 4; std::vector<u32> next; Val a{}, c{}; u32 i = 0;
    if (!k.branch) next.push_back(pc);
    else {
      i = k.iw[n - 2]; u32 t; u32 o = op_(i); a = e.v[rs_(i)]; c = e.v[rt_(i)]; int lk = link_of(i);
      if (e.pr) { e.v[e.pr] = e.pend; e.pr = 0; }
      if (lk) e.v[lk] = Val{Val::CONST, 0, pc}; if (!one(e, k.iw[n - 1])) return false;
      if (o == 0) { if (a.t != Val::CONST) return false; next.push_back(a.k); }
      else { target_of(i, pc - 8, &t); if (o == 2 || o == 3 || always(i)) next.push_back(t); else {
        if (a.t == Val::BAD || (o < 6 && o > 1 && c.t == Val::BAD)) return false;
        bool ca = a.t == Val::CNT || a.t == Val::VAR, cc = (o == 4 || o == 5) && (c.t == Val::CNT || c.t == Val::VAR);
        if (ca || cc) { /* the only use allowed: give up when the counter gets to a value */
          if (cond || !(o == 4 || o == 5)) return false; const Val& x = ca ? a : c; int other = ca ? rt_(i) : rs_(i); const Val& y = ca ? c : a;
          if (x.t != Val::CNT || y.t != Val::REG || y.k) return false; if (!e.stored && x.k) return false;
          cond = 1; d.cmp = other; d.dcmp = (i32)x.k; next.push_back(o == 5 ? t : pc); }
        else { next.push_back(t); next.push_back(pc); } } }
    }
    for (u32 t : next) {
      u32 key = key_(t, e.pr ? e.pr : (int)NONE); auto it = index.find(key); if (it == index.end()) continue;
      if (it->second == head) { bool ok = d.base < 0 || (e.stored && cond); for (int q = 1; q < 32; q++) if (written[q] && (e.v[q].t == Val::CNT || e.v[q].t == Val::VAR)) ok = false; if (e.pr && (e.pend.t == Val::CNT || e.pend.t == Val::VAR)) ok = false; if (ok) return true; continue; }
      int c0 = cond, cm = d.cmp; if (walk(it->second, e)) return true; cond = c0; d.cmp = cm; d.path.resize(np); d.fixed.resize(nf);
    }
    return false;
  }
  /* registers written on the way must be written before they are read: found by trying with the ones the last try wrote */
  Idle* find(int h) {
    head = h;
    for (int base : {-1, 29}) for (int off = 0; off < (base < 0 ? 1 : 64); off += 4) {
      if (base >= 0) { bool st = false; for (auto& b : bl) for (u32 i : b.iw) st |= op_(i) == 43 && rs_(i) == 29 && im_(i) == off; if (!st) continue; }
      memset(written, 0, sizeof written);
      for (int go = 0; go < 6; go++) {
        d = Idle(); d.base = base; d.off = off; cond = 0; Env e; e.n = 0; e.stored = false; e.pr = 0; e.pend = Val{Val::BAD, 0, 0};
        for (int q = 0; q < 32; q++) e.v[q] = Val{written[q] ? Val::BAD : Val::REG, q, 0}; e.v[0] = Val{Val::CONST, 0, 0};
        if (kpend(bl[h].key) != NONE) break; if (!walk(h, e)) break;
        bool now[32] = {}, more = false; for (u32 b : d.path) for (u32 i : bl[b].iw) { u32 o = op_(i); int w = o == 0 ? ((i & 63) == 8 ? 0 : rd_(i)) : o == 3 ? 31 : o >= 8 && o < 40 ? rt_(i) : link_of(i); if (w) now[w] = true; }
        for (int q = 0; q < 32; q++) if (now[q] && !written[q]) { written[q] = true; more = true; }
        if (!more) return new Idle(d);
      }
    }
    return nullptr;
  }
};

/* ---- translator ---- */
struct Gen {
  Buf c; Region* R; std::map<u32, int> index; int N, cur, depth; bool self;
  int L[34]; bool wr[34]; std::vector<u8> types;
  int RM, W, AB, S, LDV, LDA, A, V, T, C, X, Y, Q, Z, NEXT, JR, CND, C64; std::vector<int> turn;
  St st; u32 pc; bool ds, jr; u32 bpc, btg; bool balw; u32 kv[32], kn; /* kn: registers whose value is known, in kv */
  std::vector<std::pair<u32, u8>> hints; void hint(bool likely) { hints.push_back({(u32)c.b.size(), likely}); }
  enum { JP = 1 }; /* second parameter: wasm_jit_line */
  int local(u8 t) { types.push_back(t); return (int)types.size() + 1; }
  u32 base(u32 a) { u32 d = a - ADDR(wasm_jit_line[0]); if (d < sizeof wasm_jit_line) { get(JP); return d; } k(0); return a; }
  void get(int l) { c.op(0x20); c.u(l); } void set(int l) { c.op(0x21); c.u(l); } void tee(int l) { c.op(0x22); c.u(l); }
  void k(i32 v) { c.op(0x41); c.s(v); } void op(u8 o) { c.op(o); }
  void mem(u8 o, u32 off, int al = 0) { c.op(o); c.u(al); c.u(off); }
  void ld(u32 a) { u32 o = base(a); mem(0x28, o, 2); } void call(int f) { c.op(0x10); c.u(f); }
  void cold() { hint(false); iff(); } void iff(u8 t = VOID) { c.op(0x04); c.op(t); depth++; } void els() { c.op(0x05); } void end() { c.op(0x0b); depth--; }
  void br(int d) { c.op(0x0c); c.u(d); } void brif(int d) { c.op(0x0d); c.u(d); }
  void putm(u32 a, int l) { u32 o = base(a); get(l); mem(0x36, o, 2); } void putk(u32 a, i32 v) { u32 o = base(a); k(v); mem(0x36, o, 2); }
  int reg(int r) { if (L[r] < 0) L[r] = local(I32); return L[r]; }
  bool is(int r) { return !r || kn >> r & 1; } u32 val(int r) { return r ? kv[r] : 0; }
  void g(int r) { if (is(r)) k(val(r)); else get(reg(r)); }
  void s(int r) { if (!r) { c.op(0x1a); return; } wr[r] = true; kn &= ~(1u << r); set(reg(r)); }
  void sk(int r, u32 v) { if (!r) return; k(v); s(r); kn |= 1u << r; kv[r] = v; }
  void umin(int l, int v) { get(l); k(v); get(l); k(v); op(LTU); op(SEL); }

  /* ---- cycles ---- */
  /* kind 0 with r = 0: W is 0 as well */
  void seg(int kd, int r = 0, int off = 0) { st.g.k = kd; st.g.r = r; st.g.n = 0; st.g.off = off; for (u8& x : st.g.first) x = 255; if (kd == 2) { st.g.tab = new u8[32]; memset(st.g.tab, 255, 32); R->tabs.push_back(st.g.tab); } }
  void touch(int r) { if (!r) return; st.T |= 1u << r; if (st.g.first[r] == 255) { st.g.first[r] = st.g.n; if (st.g.k == 2) st.g.tab[r] = st.g.n; } }
  void less(int l, int n) { if (n) { get(l); k(n); op(SUB); set(l); } }
  /* RM up to date after the segment, with X cycles more if x; AB too, or 0 if zero (W as well) */
  void settle(bool x = false, bool zero = false) {
    const Seg& q = st.g; int n = q.n + q.off, m = q.k == 1 ? std::min<int>(q.first[q.r], q.n) : 0;
    if (q.k == 2) {
      get(AB); iff(); get(W); mem(0x2d, (u32)(uintptr_t)q.tab); set(Y); umin(Y, q.n); set(Q); get(AB); get(Q); get(AB); get(Q); op(LTU); op(SEL); set(Q);
      get(RM); get(Q); op(ADD); set(RM); if (!zero) { k(0); get(AB); get(Q); op(SUB); get(Y); k(q.n); op(LEU); op(SEL); set(AB); } end();
    }
    if (m || n || x) { get(RM); if (m) { umin(AB, m); op(ADD); } if (n) { k(n); op(SUB); } if (x) { get(X); op(SUB); } set(RM); }
    if (zero) { if (q.k || q.r) { k(0); set(AB); k(0); set(W); } }
    else if (q.k == 1) { if (q.first[q.r] <= q.n) { k(0); set(AB); } else if (m) { get(AB); umin(AB, m); op(SUB); set(AB); } }
  }
  /* the timestamp, once RM is up to date but for the segment */
  void now() { const Seg& q = st.g; ld(ADDR(J.base)); get(RM); op(SUB); if (q.n + q.off) { k(q.n + q.off); op(ADD); }
    if (q.k == 1) { if (int m = std::min<int>(q.first[q.r], q.n)) { umin(AB, m); op(SUB); } }
    else if (q.k == 2) { get(AB); iff(I32); get(W); mem(0x2d, (u32)(uintptr_t)q.tab); set(Q); umin(Q, q.n); set(Q); get(AB); get(Q); get(AB); get(Q); op(LTU); op(SEL); els(); k(0); end(); op(SUB); } }
  void flush() { Seg q = st.g; settle(); if (q.k == 0) seg(0, q.r); else if (q.k == 1 && q.first[q.r] <= q.n) seg(0, q.r); else seg(q.k, q.r); }
  void clearT() { if (st.T) { get(S); k(~st.T); op(AND); set(S); } st.T = 0; }
  bool easy() { return st.pend == NONE || (st.pk == 1 && st.g.k == 0); }
  /* the pending load reaches its register. Returns the extra cycles of a memory read that follows */
  int lds() {
    if (st.pend == NONE) return 2;
    int p = st.pend; get(LDV); s(p);
    if (st.pk == 1 && st.g.k == 0) { int o = st.g.n + st.g.off; get(LDA); k(255); op(AND); set(AB); k(p); set(W); st.T |= 1u << p; seg(1, p, o); }
    else {
      settle(); clearT();
      get(AB); iff(); get(W); get(AB); mem(0x3a, ADDR(J.ra)); get(S); k(1); get(W); op(SHL); op(OR); set(S); end();
      k(0); get(LDA); mem(0x3a, ADDR(J.ra) + p); get(S); k(1u << p); op(OR); set(S); get(W); k(p); op(OR); set(W);
      get(S); get(W); op(SHR); k(1); op(AND); iff(I32); get(W); mem(0x2d, ADDR(J.ra)); els(); k(0); end(); set(AB);
      get(S); k(1); get(W); op(SHL); k(-1); op(XOR); op(AND); set(S);
      seg(2);
    }
    st.pend = NONE; st.pk = 0; return 0;
  }
  /* ---- leaving ---- */
  int outer() { return N - cur + (self ? 1 : 0) + depth; }
  void quit(Desc* d) { k((i32)ADDR(*d)); set(Z); br(outer()); }
  void quit_if() { tee(Z); hint(false); brif(outer()); } /* with what is on the stack, if not 0 */
  Desc* desc(int code = 1) { Desc* d = new Desc{st, pc, btg, bpc, ds, jr, balw, (u8)code, 0, 0, 0, nullptr, {}}; R->descs.push_back(d); return d; }
  void cycles() { get(RM); get(AB); get(W); }
  /* the interpreter runs this one */
  void leave(const St& z) { St q = st; st = z; Desc* d = desc(5); st = q; quit(d); }
  /* right before n instructions of which only the last one may do more than work on registers */
  void group(const u32* w, u32 n, Line* l) {
    Desc* d = desc(4); d->n = n; d->line = l; for (u32 q = 0; q < n; q++) d->iw[q] = w[q];
    get(RM); k(st.g.n + st.g.off + n - 1); op(LES); if (l) { ld(ADDR(wasm_jit_line[(l->addr & 0xff0) >> 4])); ld(ADDR(pool[l->at])); op(SUB); k(l->addr >> 2 & 3); op(GTU); op(OR); }
    cold(); k((i32)ADDR(*d)); cycles(); get(LDA); call(2); set(Z); ld(ADDR(J.rem)); set(RM); if (l) { ld(ADDR(J.AB)); set(AB); ld(ADDR(J.W)); set(W); } get(Z); hint(false); brif(outer()); end();
  }

  /* ---- memory ---- */
  enum Where { ANY, RAM, SCR }; u32 ka; /* the address, if it is known to be in RAM or in the scratchpad */
  static u32 rb() { return (u32)(uintptr_t)MainRAM->data8; } static u32 sb() { return (u32)(uintptr_t)ScratchRAM->data8; }
  Where addr(u32 i, int al) {
    int rs = rs_(i); if (is(rs)) { ka = val(rs) + im_(i); if (!(ka & (0x5f800000 | al))) { ka = rb() + (ka & 0x1fffff); return RAM; } if ((ka & 0x7ffffc00) == 0x1f800000 && !(ka & al)) { ka = sb() + (ka & 0x3ff); return SCR; } }
    g(rs); if (im_(i)) { k(im_(i)); op(ADD); } set(A); return ANY;
  }
  void isscr() { get(A); k(0x7ffffc00); op(AND); k(0x1f800000); op(EQ); }
  void notram(int al) { get(A); k(0x5f800000 | al); op(AND); } void ram() { get(A); k(0x1fffff); op(AND); }
  /* the host's address in X and whether it is the scratchpad in C; the interpreter does the rest */
  void place(u32 i, const St& z, int al) {
    Where w = addr(i, al); if (w != ANY) { k(ka); set(X); k(w == SCR); set(C); return; }
    notram(al); tee(C); cold(); if (al) { get(A); k(al); op(AND); isscr(); op(EQZ); op(OR); } else { isscr(); op(EQZ); } cold(); leave(z); end(); end();
    get(A); k(0x3ff); op(AND); k(sb()); op(ADD); ram(); k(rb()); op(ADD); get(C); op(SEL); set(X);
  }
  void took() { settle(true, true); } /* a read ended: X cycles more, nothing left to absorb */
  void finish_load(int rt) { seg(0); st.pend = rt; st.pk = 1; }
  void load(u32 i) {
    static const u8 lo[] = {0x2c, 0x2e, 0, 0x28, 0x2d, 0x2f}; static const int al[] = {0, 1, 0, 3, 0, 1}, kd[] = {0, 2, 0, 4, 1, 3};
    int o = op_(i) - 32, rt = rt_(i), f; Where w = addr(i, al[o]); if (st.pend == rt) { f = 0; st.pend = NONE; } else f = lds();
    auto fast = [&]() { ld(ADDR(J.c5)); tee(LDA); if (f) { k(f); op(ADD); } set(X); };
    if (w == SCR) { k(0); mem(lo[o], ka); set(LDV); k(0); set(LDA); k(0); set(X); }
    else if (w == RAM) { k(0); mem(lo[o], ka); set(LDV); fast(); }
    else {
      notram(al[o]); cold(); Desc* d = desc(); d->kind = kd[o]; d->fudge = f; get(A); k((i32)ADDR(*d)); cycles(); call(0); quit_if();
      ld(ADDR(J.LDV)); set(LDV); ld(ADDR(J.LDA)); set(LDA); ld(ADDR(J.x)); set(X); ld(ADDR(J.rem)); set(RM);
      els(); ram(); mem(lo[o], rb()); set(LDV); fast(); end();
    }
    took(); finish_load(rt);
  }
  /* the time a unit is done, at a: cycles to wait in T */
  void wait(u32 a) { ld(a); ld(ADDR(J.base)); op(SUB); get(RM); op(ADD); set(T); }
  void step(u32 i) {
    u32 o = op_(i), rs = rs_(i), rt = rt_(i), rd = rd_(i), sa = sa_(i), f = i & 63; i32 im = im_(i); u32 ui = i & 0xffff; St z = st;
    st.g.n++;
    /* what is on the stack, once the pending load is done, goes to d */
    auto res = [&](int d) { if (st.pend == NONE) { s(d); return; } set(V); lds(); get(V); s(d); };
    auto known = [&](int d, u32 v) { lds(); sk(d, v); };
    auto alu = [&](u8 x) { touch(rs); touch(rt); touch(rd); if (!rd) { lds(); return; }
      if (is(rs) && is(rt)) { u32 a = val(rs), b = val(rt), v = x == ADD ? a + b : x == SUB ? a - b : x == AND ? a & b : x == OR ? a | b : x == XOR ? a ^ b : x == LTS ? (i32)a < (i32)b : a < b; known(rd, v); return; }
      if (x == ADD || x == OR) { if (!rt) { g(rs); res(rd); return; } if (!rs) { g(rt); res(rd); return; } }
      g(rs); g(rt); op(x); res(rd); };
    auto alui = [&](u8 x, i32 v) { touch(rs); touch(rt); if (!rt) { lds(); return; }
      if (is(rs)) { u32 a = val(rs); known(rt, x == ADD ? a + v : x == AND ? a & v : x == OR ? a | v : x == XOR ? a ^ v : x == LTS ? (i32)a < v : a < (u32)v); return; }
      g(rs); if (v || (x != ADD && x != OR && x != XOR)) { k(v); op(x); } res(rt); };
    auto over = [&]() { k(0); op(LTS); cold(); leave(z); end(); get(V); if (st.pend != NONE) { lds(); c.op(0x1a); get(V); } }; /* V: an addition or subtraction; the sign on the stack tells if it overflowed */
    switch (o) {
    case 0:
      switch (f) {
      case 0: case 2: case 3: touch(rt); touch(rd); if (!rd) { lds(); return; } if (is(rt)) { u32 b = val(rt); known(rd, f == 0 ? b << sa : f == 2 ? b >> sa : (u32)((i32)b >> sa)); return; }
        g(rt); if (sa) { k(sa); op(f == 0 ? SHL : f == 2 ? SHR : SAR); } res(rd); return;
      case 4: case 6: case 7: touch(rs); touch(rt); touch(rd); if (!rd) { lds(); return; } g(rt); g(rs); op(f == 4 ? SHL : f == 6 ? SHR : SAR); res(rd); return;
      case 16: case 18: {
        touch(rd); lds(); flush(); u32 md = ADDR(PSXJit::c->muldiv_ts_done);
        wait(md); get(T); k(0); op(GTS); iff(); get(T); k(1); op(EQ); iff(); k(0); ld(ADDR(J.base)); get(RM); op(SUB); mem(0x36, md, 2); els();
        if (st.g.k) { get(AB); get(T); op(SUB); k(0); get(AB); get(T); op(GTU); op(SEL); set(AB); } get(RM); get(T); op(SUB); set(RM); end(); end();
        if (rd) { get(reg(f == 16 ? 32 : 33)); s(rd); } return; }
      case 17: case 19: touch(rs); g(rs); wr[f == 17 ? 32 : 33] = true; set(reg(f == 17 ? 32 : 33)); lds(); return;
      case 24: case 25: {
        touch(rs); touch(rt); k(0); now();
        g(rs); if (f == 24) { g(rs); k(31); op(SAR); op(XOR); } k(0x400); op(OR); op(0x67); mem(0x2d, ADDR(PSXJit::c->MULT_Tab24)); op(ADD); mem(0x36, ADDR(PSXJit::c->muldiv_ts_done), 2);
        u8 x = f == 24 ? 0xac : 0xad; g(rs); op(x); g(rt); op(x); op(0x7e); tee(C64); op(0xa7); wr[32] = wr[33] = true; set(reg(33)); get(C64); c.op(0x42); c.s(32); op(0x88); op(0xa7); set(reg(32)); lds(); return; }
      case 26: case 27: {
        touch(rs); touch(rt); int hi = reg(32), lo = reg(33); wr[32] = wr[33] = true;
        g(rt); op(EQZ); iff(); if (f == 26) { k(1); k(-1); g(rs); k(0); op(LTS); op(SEL); } else k(-1); set(lo); g(rs); set(hi);
        els(); if (f == 26) { g(rs); k(INT32_MIN); op(EQ); g(rt); k(-1); op(EQ); op(AND); iff(); k(INT32_MIN); set(lo); k(0); set(hi); els(); }
        g(rs); g(rt); op(f == 26 ? 0x6d : 0x6e); set(lo); g(rs); g(rt); op(f == 26 ? 0x6f : 0x70); set(hi); if (f == 26) end(); end();
        k(0); now(); k(37); op(ADD); mem(0x36, ADDR(PSXJit::c->muldiv_ts_done), 2); lds(); return; }
      case 32: case 34:
        touch(rs); touch(rt); touch(rd); g(rs); g(rt); op(f == 32 ? ADD : SUB); set(V);
        g(rs); g(rt); op(XOR); if (f == 32) { k(-1); op(XOR); } g(rs); get(V); op(XOR); op(AND); over(); s(rd); return;
      case 33: alu(ADD); return; case 35: alu(SUB); return; case 36: alu(AND); return; case 37: alu(OR); return; case 38: alu(XOR); return;
      case 39: touch(rs); touch(rt); touch(rd); g(rs); g(rt); op(OR); k(-1); op(XOR); if (rd) res(rd); else { c.op(0x1a); lds(); } return;
      case 42: alu(LTS); return; case 43: alu(LTU); return;
      } return;
    case 8: touch(rs); touch(rt); g(rs); k(im); op(ADD); set(V); g(rs); k(im); op(XOR); k(-1); op(XOR); g(rs); get(V); op(XOR); op(AND); over(); s(rt); return;
    case 9: alui(ADD, im); return; case 10: alui(LTS, im); return; case 11: alui(LTU, im); return;
    case 12: alui(AND, ui); return; case 13: alui(OR, ui); return; case 14: alui(XOR, ui); return;
    case 15: touch(rt); known(rt, ui << 16); return;
    case 16: lds(); ld(ADDR(PS_CPU::CP0.Regs[rd])); set(LDV); k(0); set(LDA); st.pend = rt; st.pk = 2; return;
    case 18: {
      u32 gd = ADDR(PSXJit::c->gte_ts_done);
      if (rs == 4 || rs == 6) { g(rt); set(V); }
      lds(); flush(); wait(gd);
      if (rs == 0 || rs == 2) {
        get(T); k(0); get(T); k(0); op(GTS); op(SEL); set(LDA); get(RM); get(LDA); op(SUB); set(RM);
        k(rd | (rs == 2 ? 32 : 0)); call(4); set(LDV); st.pend = rt; st.pk = 2; return;
      }
      waited();
      if (rs >= 16) { k(0); k(i); call(3); ld(ADDR(J.base)); op(ADD); get(RM); op(SUB); mem(0x36, gd, 2); }
      else { k(rd | (rs == 6 ? 32 : 0)); get(V); call(5); }
      return; }
    case 32: case 33: case 35: case 36: case 37: touch(rs); load(i); return;
    case 34: case 38: {
      touch(rs); place(i, z, 0); int fu; if (st.pend == (int)rt) { get(LDV); set(V); st.pend = NONE; fu = 0; } else { g(rt); set(V); fu = lds(); }
      get(X); k(3); op(AND); if (o == 34) { k(3); op(XOR); } k(3); op(SHL); set(T); get(X); k(-4); op(AND); mem(0x28, 0, 2); set(LDV);
      if (o == 34) { get(V); k(1); get(T); op(SHL); k(1); op(SUB); op(AND); get(LDV); get(T); op(SHL); op(OR); }
      else { get(V); k(-1); get(T); op(SHR); k(-1); op(XOR); op(AND); get(LDV); get(T); op(SHR); op(OR); }
      set(LDV); k(0); ld(ADDR(J.c5)); get(C); op(SEL); set(LDA); get(LDA); if (fu) { k(0); k(fu); get(C); op(SEL); op(ADD); } set(X); took(); finish_load(rt); return; }
    case 40: case 41: case 43: {
      int al = o == 40 ? 0 : o == 41 ? 1 : 3; u8 so = o == 40 ? 0x3a : o == 41 ? 0x3b : 0x36;
      touch(rs); touch(rt); if (addr(i, al) != ANY) { k(0); g(rt); mem(so, ka); }
      else {
        notram(al); cold(); Desc* d = desc(); d->st.T = z.T; d->kind = al + 1; get(A); g(rt); k((i32)ADDR(*d)); cycles(); call(1); tee(Z); iff(); get(Z); k(1); op(NE); brif(outer()); ld(ADDR(J.rem)); set(RM); end();
        els(); ram(); g(rt); mem(so, rb()); end();
      }
      lds(); return; }
    case 42: case 46: {
      touch(rs); touch(rt); place(i, z, 0); get(X); k(3); op(AND); if (o == 42) { k(3); op(XOR); } k(3); op(SHL); set(T);
      get(X); k(-4); op(AND); tee(X); get(X); mem(0x28, 0, 2);
      if (o == 42) { k(-1); get(T); op(SHR); k(-1); op(XOR); op(AND); g(rt); get(T); op(SHR); op(OR); }
      else { k(1); get(T); op(SHL); k(1); op(SUB); op(AND); g(rt); get(T); op(SHL); op(OR); }
      mem(0x36, 0, 2); lds(); return; }
    case 50: case 58: {
      place(i, z, 3); u32 gd = ADDR(PSXJit::c->gte_ts_done); int fu = 0; if (o == 50) fu = lds();
      flush(); wait(gd); waited();
      if (o == 50) { k(rt); get(X); mem(0x28, 0, 2); call(5); k(0); ld(ADDR(J.c5)); if (fu != 1) { k(fu - 1); op(ADD); } get(C); op(SEL); set(X); st.g.r = 1; took(); seg(0); return; }
      get(X); k(rt); call(4); mem(0x36, 0, 2); lds(); return; }
    }
  }
  void waited() { get(RM); get(T); k(0); get(T); k(0); op(GTS); op(SEL); op(SUB); set(RM); }
  void to(int j) { int base = depth + (self ? 1 : 0); if (j == cur && self) br(depth); else if (j > cur) br(base + j - cur - 1); else { k(j); set(NEXT); br(base + N - 1 - cur); } }
  void gone(u32 t, bool r) { pc = t; Desc* d = desc(0); d->kind = 100; d->jr = r; quit(d); }
  void go(u32 t) { auto it = index.find(key_(t, st.pend)); if (it != index.end() && in_ram(t)) to(it->second); else gone(t, false); }
  void block(Block& b) {
    size_t n = b.iw.size(); depth = 0; kn = 0;
#ifdef WJ_COUNT
    k(0); ld(ADDR(b.hits)); k(1); op(ADD); mem(0x36, ADDR(b.hits), 2);
#endif
    for (size_t q = 0; q < R->idles.size(); q++) {
      Idle* d = R->idles[q]; auto it = std::find(d->path.begin(), d->path.end(), (u32)cur); int l = turn[q];
      if (it == d->path.end()) { k(-1); set(l); continue; }
      int x = (int)(it - d->path.begin());
      if (x) { k(x + 1); k(-1); get(l); k(x); op(EQ); op(SEL); set(l); continue; }
      get(l); k((i32)d->path.size()); op(EQ); iff();
      putm(ADDR(J.S), S); if (d->base >= 0) { k(0); g(d->base); k(d->off); op(ADD); mem(0x36, ADDR(J.slot), 2); if (d->cmp >= 0) { k(0); g(d->cmp); mem(0x36, ADDR(J.cmp), 2); } }
      get(RM); k((i32)ADDR(*d)); cycles(); call(6); op(SUB); set(RM); els(); putk(ADDR(J.seen), 0); end(); k(1); set(l);
    }
    pc = kpc(b.key); ds = false; jr = false; btg = bpc = 0; balw = false; st.pend = kpend(b.key); st.pk = 2; st.T = 0; seg(2); size_t fresh = 0; /* where the next group starts */
    for (size_t q = 0; q < n; q++, pc += 4) {
      u32 i = b.iw[q]; bool slot = b.branch && q == n - 1;
      if (!q || !(pc & 15) || q == fresh || slot) {
        Line* l = nullptr; u32 m = std::min<u32>((u32)(n - q), 4 - (pc >> 2 & 3)), z = 1;
        if (!q || !(pc & 15)) { l = new Line{pool_n++, pc, m, {}, {}, 0}; pool[l->at] = 0xfffffffcu; for (u32 x = 0; x < m; x++) l->w[x] = b.iw[q + x]; R->lines.push_back(l); }
        if (easy()) while (z < m && plain(b.iw[q + z - 1]) && !(b.branch && q + z == n - 1)) z++;
        group(&b.iw[q], z, l); fresh = q + z;
      }
      if (b.branch && q == n - 2) {
        u32 o = op_(i), rs = rs_(i), rt = rt_(i); bpc = pc; btg = 0; balw = always(i); target_of(i, pc, &btg); jr = o == 0; st.g.n++; int lk = link_of(i);
        if (o == 0) { touch(rs); touch(rd_(i)); g(rs); set(JR); }
        else if (o == 1) { touch(rs); touch(lk); if (!balw) { g(rs); k(0); op(rt & 1 ? GES : LTS); set(CND); } }
        else if (o == 3) touch(31);
        else if (o >= 4) { touch(rs); if (o < 6) touch(rt); if (!balw) { g(rs); if (o < 6) g(rt); else k(0); op(o == 4 ? EQ : o == 5 ? NE : o == 6 ? LES : GTS); set(CND); } }
        lds(); if (lk) sk(lk, pc + 8); ds = true; continue;
      }
      step(i);
    }
    settle(); clearT();
    if (!b.branch) { go(pc); return; }
    if (jr) {
      int tried = 0; for (auto& q : R->blocks) if (q.ret && kpend(q.key) == st.pend && tried++ < 12) { get(JR); k(kpc(q.key)); op(EQ); iff(); to(index[q.key]); end(); }
      gone(0, true); return;
    }
    if (!balw) { get(CND); iff(); go(btg); end(); go(bpc + 8); } else go(btg);
  }
  void make(Region* r) {
    R = r; N = (int)r->blocks.size(); for (int q = 0; q < N; q++) index[r->blocks[q].key] = q; for (int q = 0; q < 34; q++) { L[q] = -1; wr[q] = false; }
    for (int* l : {&RM, &W, &AB, &S, &LDV, &LDA, &A, &V, &T, &C, &X, &Y, &Q, &Z, &NEXT, &JR, &CND}) *l = local(I32); C64 = local(I64);
    { std::vector<bool> used(N); for (int q = 0; q < N && r->idles.size() < 3; q++) if (!used[q]) { Finder f(index, r->blocks); if (Idle* d = f.find(q)) { r->idles.push_back(d); for (u32 b : d->path) used[b] = true; turn.push_back(local(I32)); } } }
    for (cur = 0; cur < N; cur++) {
      Block& b = r->blocks[cur]; u32 t = 0; self = b.branch && target_of(b.iw[b.iw.size() - 2], kpc(b.key) + 4 * ((u32)b.iw.size() - 2), &t) && key_(t, b.out) == b.key;
      c.op(0x0b); if (self) { c.op(0x03); c.op(VOID); } block(b); if (self) c.op(0x0b); c.op(0x00);
    }
    Buf body; std::swap(body, c); PS_CPU* p = PSXJit::c;
    c.u((u32)types.size()); for (u8 ty : types) { c.u(1); c.op(ty); }
    auto home = [&](int q) { return q == 32 ? ADDR(p->HI) : q == 33 ? ADDR(p->LO) : ADDR(p->GPR[q]); };
    std::pair<int, u32> io[] = {{RM, ADDR(J.rem)}, {W, ADDR(J.W)}, {AB, ADDR(J.AB)}, {S, ADDR(J.S)}, {LDV, ADDR(J.LDV)}, {LDA, ADDR(J.LDA)}, {JR, ADDR(J.jr)}, {CND, ADDR(J.cnd)}};
    for (int q = 1; q < 34; q++) if (L[q] >= 0) { ld(home(q)); set(L[q]); }
    for (auto& x : io) { ld(x.second); set(x.first); } get(0); set(NEXT); for (int l : turn) { k(-1); set(l); }
    /* block { loop { block... br_table } } */
    c.op(0x02); c.op(VOID); c.op(0x03); c.op(VOID); for (int q = 0; q < N; q++) { c.op(0x02); c.op(VOID); }
    get(NEXT); c.op(0x0e); c.u(N - 1); for (int q = 0; q < N; q++) c.u(q);
    for (auto& h : hints) h.first += (u32)c.b.size(); c.add(body); c.op(0x0b); c.op(0x00); c.op(0x0b);
    for (int q = 1; q < 34; q++) if (wr[q]) putm(home(q), L[q]);
    for (auto& x : io) putm(x.second, x.first);
    get(Z); c.op(0x0b);
  }
  std::vector<u8> module() {
    Buf m; static const u8 h[8] = {0, 'a', 's', 'm', 1, 0, 0, 0}; for (u8 x : h) m.op(x);
    auto sect = [&](u8 id, const Buf& b) { m.op(id); m.u((u32)b.b.size()); m.add(b); };
    /* types by arguments: 0 (5)->1, 1 (6)->1, 2 (4)->1, 3 (1)->1, 4 (2)->0 */
    Buf t; t.u(6); static const u8 ar[6][2] = {{5, 1}, {6, 1}, {4, 1}, {1, 1}, {2, 0}, {2, 1}}; for (auto& a : ar) { t.op(0x60); t.u(a[0]); for (int q = 0; q < a[0]; q++) t.op(I32); t.u(a[1]); if (a[1]) t.op(I32); } sect(1, t);
    Buf im; im.u(8); auto nm = [&](char x) { im.u(1); im.op('e'); im.u(1); im.op(x); }; nm('m'); im.op(2); im.op(0); im.u(1); static const u8 ft[7] = {0, 1, 0, 3, 3, 4, 2}; for (int q = 0; q < 7; q++) { nm("abcdefg"[q]); im.op(0); im.u(ft[q]); } sect(2, im);
    Buf f; f.u(1); f.u(5); sect(3, f); Buf e; e.u(1); e.u(1); e.op('f'); e.op(0); e.u(7); sect(7, e);
    if (hints.size()) { Buf h; const char* nm = "metadata.code.branch_hint"; h.u((u32)strlen(nm)); for (const char* q = nm; *q; q++) h.op(*q); h.u(1); h.u(7); h.u((u32)hints.size()); for (auto& x : hints) { h.u(x.first); h.u(1); h.op(x.second); } sect(0, h); }
    Buf s; s.u(1); s.u((u32)c.b.size()); s.add(c); sect(10, s); return m.b;
  }
};

/* ---- regions ---- */
static void kill(int id) {
  Region* r = regions[id]; if (!r->live) return; r->live = false; u32 lo = BASE + (u32)id * 64;
  for (auto& b : r->blocks) { auto it = codes.find(b.key); if (it != codes.end() && it->second - lo < 64) put(b.key, 0); }
}
static u32 publish(int id) {
  Region* r = regions[id]; r->live = true; r->stale = 0; u32 me = 0;
  for (size_t q = 0; q < r->blocks.size(); q++) { u32 key = r->blocks[q].key, v = BASE + (u32)id * 64 + (u32)q; if (key == r->entry) { me = v; put(key, v); } else { u32& x = codes[key]; if (x < BASE || x == NOJIT) put(key, v); } }
  return me;
}
static void clear_all() {
  for (Region* r : regions) { wj_drop(r->slot); free_slots.push_back(r->slot); for (Line* l : r->lines) delete l; for (u8* t : r->tabs) delete[] t; for (Desc* d : r->descs) delete d; for (Idle* d : r->idles) delete d; delete r; }
  regions.clear(); pool_n = 0; if (contents.size() > 190000) contents.clear(); wasm_jit_lines_reset(); codes.clear(); by_entry.clear(); memset(quick, 0, sizeof quick);
}
#ifdef WJ_TRACE
static double t_build; static u32 n_build, n_revive, n_bytes, n_stale; static std::map<u32, u32> why, where; unsigned wasm_jit_why[8];
#endif
static u32 build(u32 key) {
  auto& old = by_entry[key];
  for (int id : old) { Region* r = regions[id]; if (r->live) continue; bool same = true; for (auto& b : r->blocks) for (size_t q = 0; same && q < b.iw.size(); q++) same = word(kpc(b.key) + (u32)q * 4) == b.iw[q]; if (same) return publish(id); }
  if (pool_n > POOL - 1000 || contents.size() > 190000 || regions.size() > 6000 || old.size() > 32) { clear_all(); return 0; }
  Region* r = new Region{0, key, 0, false, false, 0, {}, {}, {}, {}, {}}; std::vector<u32> q{key}, rets, pends; std::map<u32, int> seen; std::map<u32, bool> isret; u32 total = 0;
  auto combine = [&]() { for (u32 a : rets) for (u32 p : pends) { u32 k = key_(a, p); if (!isret[k]) { isret[k] = true; q.push_back(k); } } };
  for (size_t h = 0; h < q.size() && r->blocks.size() < MAX_BLOCKS && total < MAX_INSTS; h++) {
    u32 kk = q[h]; if (seen.count(kk) || !in_ram(kpc(kk))) continue; seen[kk] = 1;
    Block b; if (!scan(kk, b)) { if (!h) { delete r; return NOJIT; } continue; }
    total += (u32)b.iw.size(); r->blocks.push_back(b); u32 e = kpc(kk) + 4 * (u32)b.iw.size();
    if (!b.branch) { q.push_back(key_(e, b.out)); continue; }
    u32 i = b.iw[b.iw.size() - 2], t;
    if (target_of(i, e - 8, &t)) { if (in_ram(t)) q.push_back(key_(t, b.out)); if (!link_of(i) && !always(i)) q.push_back(key_(e, b.out)); }
    else if ((i & 63) == 8 && std::find(pends.begin(), pends.end(), (u32)b.out) == pends.end()) { pends.push_back(b.out); combine(); }
    if (link_of(i)) { if (!always(i)) q.push_back(key_(e, b.out)); if (std::find(rets.begin(), rets.end(), e) == rets.end()) { rets.push_back(e); if (std::find(pends.begin(), pends.end(), (u32)NONE) == pends.end()) pends.push_back(NONE); combine(); } }
  }
  for (auto& b : r->blocks) { b.ret = isret[b.key]; for (u32 i : b.iw) r->gte |= gte(i); }
  std::sort(r->blocks.begin(), r->blocks.end(), [](const Block& x, const Block& y) { return kpc(x.key) != kpc(y.key) ? kpc(x.key) < kpc(y.key) : x.key < y.key; });
  Gen g; g.make(r); std::vector<u8> m = g.module();
#ifdef WJ_TRACE
  n_bytes += m.size();
#endif
  int fn[7] = {(int)(uintptr_t)&PSXJit::rd, (int)(uintptr_t)&PSXJit::wr, (int)(uintptr_t)&PSXJit::slow, (int)(uintptr_t)&PSXJit::gop, (int)(uintptr_t)&PSXJit::grd, (int)(uintptr_t)&PSXJit::gwr, (int)(uintptr_t)&PSXJit::idle};
  int slot = 0; if (!free_slots.empty()) { slot = free_slots.back(); free_slots.pop_back(); }
  r->slot = wj_build(m.data(), (int)m.size(), fn, slot);
  if (!r->slot) { if (slot) free_slots.push_back(slot); delete r; return NEVER; }
  regions.push_back(r); int id = (int)regions.size() - 1; by_entry[key].push_back(id); return publish(id);
}

void PSXJit::leave(PS_CPU* cpu) {
  cpu->BACKED_PC = J.pc; cpu->BACKED_new_PC = J.npc; cpu->BDBT = J.bdbt; cpu->BACKED_LDWhich = J.LDW; cpu->BACKED_LDValue = J.LDV; cpu->LDAbsorb = J.LDA;
  for (int k = 1; k < 32; k++) cpu->ReadAbsorb[k] = J.S >> k & 1 ? J.ra[k] : 0; cpu->ReadAbsorb[J.W] = J.AB; cpu->ReadAbsorbWhich = J.W;
}
int PSXJit::enter(Region* r, u32 v) {
  J.code = J.skip = 0; const Desc* d = (const Desc*)(uintptr_t)((int (*)(int, u32*))(uintptr_t)r->slot)((v - BASE) & 63, wasm_jit_line);
  fix(d); return J.code ? J.code : d->code == 5 ? 1 : d->code;
}
i32 PSXJit::run(PS_CPU* cpu, i32 ts, int* again) {
  static void* ram; *again = 0; J.skip = 0; J.force = 0;
  if (c != cpu || ram != MainRAM) { if (c) clear_all(); c = cpu; ram = MainRAM; wasm_jit_lines_reset(); }
  if (!wasm_jit_on || PS_CPU::IPCache || psx_gte_overclock || !(PS_CPU::BIU & 0x800) || (PS_CPU::CP0.SR & 0x10000)) return ts;
  /* what counts is how often a block runs: every 64 frames the counts start again */
  static i32 last; static int frames; if (ts < last && ++frames >= 64) { frames = 0; for (auto& q : quick) if (q.val < HOT) q.val = 0; for (auto& x : codes) if (x.second < HOT) x.second = 0; } last = ts;
  u32 pc = cpu->BACKED_PC; int pend = cpu->BACKED_LDWhich; bool in = false;
  if (!pend) { *again = 1; return ts; }
  for (;;) {
    if (!in_ram(pc)) break;
    u32 key = key_(pc, pend), v; auto& q = quick[qi(key)];
    if (q.key == key) v = q.val; else { auto it = codes.find(key); v = it == codes.end() ? 0 : it->second; q.key = key; q.val = v; }
    if (v < BASE) {
      if (++v < HOT) { q.val = v; break; }
#ifdef WJ_TRACE
      double t0 = emscripten_get_now(); size_t was = regions.size(); v = build(key); t_build += emscripten_get_now() - t0; if (regions.size() > was) n_build++; else if (v < NEVER) n_revive++;
#else
      v = build(key);
#endif
      put(key, v); if (v < BASE) break;
    }
    if (v == NEVER) break;
    if (v == NOJIT) { Block b; if (scan(key, b)) put(key, HOT - 1); *again = 1; break; }
    Region* r = regions[(v - BASE) >> 6]; if (r->gte && !(PS_CPU::CP0.SR & 1u << 30)) { *again = 1; break; }
    if (!in) {
      if (cpu->ReadAbsorb[0]) { *again = 1; break; }
      in = true; J.W = cpu->ReadAbsorbWhich; J.AB = cpu->ReadAbsorb[J.W]; J.S = 0; J.LDW = pend; J.LDV = cpu->BACKED_LDValue; J.LDA = cpu->LDAbsorb; J.pc = pc; J.npc = pc + 4; J.bdbt = 0;
      for (int k = 1; k < 32; k++) { J.ra[k] = cpu->ReadAbsorb[k]; if (J.ra[k] && k != J.W) J.S |= 1u << k; } J.ra[0] = 0; limit(ts);
    }
#ifdef WJ_TRACE
    if (checking && r->checks < 8) { r->checks++; leave(cpu); check(cpu, r, v, J.base - J.rem); }
#endif
    int e = enter(r, v); pc = J.pc; pend = J.LDW;
#ifdef WJ_TRACE
    if (e == 1) { u32 i = word(pc); why[op_(i) == 0 ? 100 + (i & 63) : op_(i)]++; } else if (e == 2) { i32 d = J.rem; why[J.limit == INT32_MIN ? 1020 : d < 0 ? 1021 : d < 50 ? 1022 : d < 100 ? 1023 : d < 200 ? 1024 : d < 400 ? 1025 : 1026]++; if (d >= 400) where[pc]++; } else why[1000 + e]++;
#endif
    if (e == 3 && ++r->stale > 2) {
#ifdef WJ_TRACE
      n_stale++;
#endif
      kill((v - BASE) >> 6); }
    if (e) { *again = e != 2; break; } /* 1 not for us, 2 a miss too close to an event, 3 other code, 4 interrupt or end of the frame */
  }
  if (!in) return ts;
  leave(cpu); ts = J.base - J.rem;
  for (i32 q = 0, at = J.pc; q < J.skip; q++) ts += simple(cpu, word(at + q * 4));
  return ts;
}
int32_t wasm_jit_run(PS_CPU* cpu, int32_t ts, int* again) { return PSXJit::run(cpu, ts, again); }

#ifdef WJ_TRACE
#include <stdio.h>
#include <zlib.h>
/* runs the region, goes back, runs the interpreter to the same point and compares. Leaves everything as it was */
void PSXJit::check(PS_CPU* p, Region* r, u32 v, i32 ts) {
  static u8 *ram0 = new u8[2 << 20], *ram1 = new u8[2 << 20]; static StateMem a{}, g1{}, g2{}; if (!a.data) for (StateMem* q : {&a, &g1, &g2}) { q->data = (u8*)malloc(1 << 20); q->malloced = 1 << 20; } auto keep = J; static u32 lines[256], pools[POOL];
  auto save = [&]() { a.loc = a.len = 0; p->StateAction(&a, 0, false); }; auto load = [&]() { a.loc = 0; p->StateAction(&a, 0x9999, false); };
  auto snap = [&](std::vector<u32>& o) {
    for (int k = 1; k < 32; k++) o.push_back(p->GPR[k]); for (int k = 0; k < 32; k++) o.push_back(p->ReadAbsorb[k]);
    bool pe = p->BACKED_LDWhich != 0x20; for (u32 x : {p->LO, p->HI, p->BACKED_PC, p->BACKED_new_PC, (u32)p->BDBT, p->BACKED_LDWhich, pe ? p->BACKED_LDValue : 0, pe ? p->LDAbsorb : 0, (u32)p->gte_ts_done, (u32)p->muldiv_ts_done, (u32)p->ReadAbsorbWhich}) o.push_back(x);
    for (u32 x : p->ICache_Bulk) o.push_back(x); for (u32 k = 0; k < 256; k++) o.push_back(ScratchRAM->data32[k]);
  };
  memcpy(ram0, MainRAM->data8, 2 << 20); save(); memcpy(lines, wasm_jit_line, sizeof lines); memcpy(pools, pool, pool_n * 4); impure = false;
  /* hardware must not be touched twice: a dry run is only possible if nothing reaches it */
  static int lg = 0; if (lg++ < 300) printf("[wj] a %08x pend %d ts %d lim %d v %x\n", J.pc, J.LDW, ts, J.limit, v);
  extern int wasm_jit_dry; wasm_jit_dry = 1;
  int e = enter(r, v); wasm_jit_dry = 0; i32 t1 = J.base - J.rem; leave(p); std::vector<u32> s1, s2; snap(s1); auto after = J;
  g1.loc = g1.len = 0; GTE_StateAction(&g1, 0, false); memcpy(ram1, MainRAM->data8, 2 << 20);
  memcpy(MainRAM->data8, ram0, 2 << 20); load();
  if (lg < 300) printf("[wj] b %08x sale %d ts %d imp %d\n", after.pc, e, t1, impure);
  if (!impure && t1 >= ts) {
    n_checked++; wasm_jit_ref = 1; wasm_jit_ref_ts = t1; wasm_jit_ref_pc = after.pc; wasm_jit_ref_bdbt = after.bdbt; wasm_jit_ref_ld = after.LDW; PS_CPU::next_event_ts = INT32_MAX;
    i32 t2 = p->RunReal<false, false, false>(ts); wasm_jit_ref = 0; snap(s2); g2.loc = g2.len = 0; GTE_StateAction(&g2, 0, false);
    int bad = 0; char l[600]; int z = 0; if (t1 != t2) { bad++; z += snprintf(l + z, 60, " ts %d/%d", t1 - ts, t2 - ts); }
    for (size_t k = 0; k < s1.size(); k++) if (s1[k] != s2[k] && bad++ < 8) z += snprintf(l + z, 60, " %s%d %x/%x", k < 31 ? "r" : k < 63 ? "ra" : k < 74 ? "x" : "m", (int)(k < 31 ? k + 1 : k < 63 ? k - 31 : k < 74 ? k - 63 : k - 74), s1[k], s2[k]);
    if (g1.len != g2.len || memcmp(g1.data, g2.data, g1.len)) { bad++; z += snprintf(l + z, 60, " gte"); }
    for (u32 k = 0; k < 2 << 18; k++) if (((u32*)ram1)[k] != MainRAM->data32[k] && bad++ < 8) z += snprintf(l + z, 60, " ram%x %x/%x", k * 4, ((u32*)ram1)[k], MainRAM->data32[k]);
    if (bad) {
      checking--; printf("[wj] MAL region %08x desde %08x pend %d hasta %08x sale %d W %d AB %d S %x:%s\n", r->entry, keep.pc, keep.LDW, after.pc, e, keep.W, keep.AB, keep.S, l);
      if (r->blocks.size() < 6) for (auto& b : r->blocks) { char t[1000]; int y = 0; for (u32 i : b.iw) if (y < 900) y += snprintf(t + y, 20, " %08x", i); printf("[wj]   %08x%s\n", b.key, t); }
    }
    memcpy(MainRAM->data8, ram0, 2 << 20); load();
  }
  J = keep; memcpy(wasm_jit_line, lines, sizeof lines); memcpy(pool, pools, pool_n * 4); limit(ts);
}
int wasm_jit_dry;
u32 PSXJit::sum(PS_CPU* p, u32 s) {
  u32 v[] = {p->LO, p->HI, p->BACKED_PC, p->BACKED_new_PC, p->BDBT, p->BACKED_LDWhich, p->BACKED_LDWhich == 0x20 ? 0 : p->BACKED_LDValue, p->BACKED_LDWhich == 0x20 ? 0 : p->LDAbsorb, (u32)p->gte_ts_done, (u32)p->muldiv_ts_done, p->ReadAbsorbWhich, PS_CPU::CP0.SR, PS_CPU::CP0.CAUSE, PS_CPU::CP0.EPC};
  s = crc32(s, (const u8*)&p->GPR[1], 31 * 4); s = crc32(s, p->ReadAbsorb, 32); s = crc32(s, (const u8*)v, sizeof v); s = crc32(s, ScratchRAM->data8, 1024); return crc32(s, (const u8*)p->ICache_Bulk, sizeof p->ICache_Bulk);
}
void wasm_jit_trace(PS_CPU* cpu, i32 ts) {
  static int n = 0; static uint32_t sum = 0, tot = 0;
  static int want = -1; if (want < 0) want = EM_ASM_INT({ return (globalThis.__check || (globalThis.parent || {}).__check) ? 12 : 0; });
  if (!n) { auto num = [](int k, u32& v) { int x = EM_ASM_INT({ const w = globalThis.__wj || (globalThis.parent || {}).__wj; return w ? w[$0] : 0; }, k); if (x) v = x; }; num(0, HOT); num(1, MAX_BLOCKS); num(2, MAX_INSTS); }
  if (!n) wasm_jit_on = !EM_ASM_INT({ return (globalThis.__nojit || (globalThis.parent || {}).__nojit) ? 1 : 0; });
  int mark = EM_ASM_INT({ const w = globalThis.parent && globalThis.parent.__mark ? globalThis.parent : globalThis; const m = w.__mark || 0; w.__mark = 0; return m; });
  if (mark) { checking = want; n = 0; sum = 0; tot = 0; printf("[wj] marca\n"); }
  n++; tot += ts; sum = crc32(sum, (const u8*)&ts, 4); sum = PSXJit::sum(cpu, sum);
  if (n % 50) return;
  printf("[wj] cuadro %d ram %08lx cpu %08x ciclos %u regiones %d\n", n, crc32(0, MainRAM->data8, 2048 * 1024), sum, tot, (int)regions.size());
#ifdef WJ_COUNT
  if (n % 250 == 0) {
    std::vector<Block*> v; double all = 0; for (Region* r : regions) for (auto& b : r->blocks) if (b.hits) { v.push_back(&b); all += (double)b.hits * b.iw.size(); }
    std::sort(v.begin(), v.end(), [](Block* x, Block* y) { return (double)x->hits * x->iw.size() > (double)y->hits * y->iw.size(); });
    double bl = 0; for (Block* b : v) bl += b->hits;
    printf("[wj] cuenta %.0f instrucciones/cuadro, %.0f bloques/cuadro\n", all / 250, bl / 250);
    for (size_t k = 0; k < v.size() && k < 25; k++) { char t[700]; int y = 0; for (u32 i : v[k]->iw) if (y < 600) y += snprintf(t + y, 20, " %08x", i); printf("[wj] top %08x %.0f/cuadro %.1f%%%s\n", v[k]->key, v[k]->hits / 250., v[k]->hits * 100. * v[k]->iw.size() / all, t); }
    if (n == 250) for (int w = 0; w < 3 && w * 4 < (int)v.size(); w++) for (Region* r : regions) if (!r->blocks.empty() && v[w * 4] >= &r->blocks[0] && v[w * 4] <= &r->blocks.back()) {
      int tot = 0; for (auto& b : r->blocks) tot += b.iw.size(); Gen g; r->idles.clear(); g.make(r); std::vector<u8> m = g.module(); printf("[wj] vol %d bloques %d instr %d bytes %d idles %d\n", w, (int)r->blocks.size(), tot, (int)m.size(), (int)r->idles.size());
      for (size_t q = 0; q < m.size(); q += 1000) { char t[2100]; int y = 0; for (size_t z = q; z < m.size() && z < q + 1000; z++) y += snprintf(t + y, 3, "%02x", m[z]); printf("[wj] hex %d %s\n", w, t); } }
    for (Block* b : v) b->hits = 0;
  }
#endif
  if (n % 500 == 0) { printf("[wj] compilar %.0f ms, %u nuevas, %u recuperadas, %u cambiadas, %u KB, %u comprobadas\n", t_build, n_build, n_revive, n_stale, n_bytes >> 10, n_checked);
    std::vector<std::pair<u32, u32>> v; for (auto& x : why) v.push_back({x.second, x.first}); std::sort(v.rbegin(), v.rend()); char l[400]; int z = 0; for (size_t k = 0; k < v.size() && k < 10; k++) z += snprintf(l + z, sizeof l - z, " %u:%u", v[k].second, v[k].first); printf("[wj] motivo%s\n", l); why.clear(); v.clear(); for (auto& x : where) v.push_back({x.second, x.first}); std::sort(v.rbegin(), v.rend()); z = 0; l[0] = 0; for (size_t k = 0; k < v.size() && k < 10; k++) z += snprintf(l + z, sizeof l - z, " %x:%u", v[k].second, v[k].first); printf("[wj] motivo limite dma %u linea %u gpu %u cd %u reloj %u mando %u esperando %u\n", wasm_jit_why[0], wasm_jit_why[1], wasm_jit_why[2], wasm_jit_why[3], wasm_jit_why[4], wasm_jit_why[5], wasm_jit_why[6]); memset(wasm_jit_why, 0, sizeof wasm_jit_why); { printf("[wj] motivo lento %u/cuadro: linea distinta %u (sin saber %u, fallo %u), con linea %u, eventos %u\n", n_slow[0] / 500, n_slow[1] / 500, n_slow[2] / 500, n_slow[3] / 500, n_slow[4] / 500, n_slow[5] / 500); memset(n_slow, 0, sizeof n_slow); static u32 a, b; printf("[wj] motivo esperas %.0f/cuadro, %.0f ciclos/cuadro\n", (idle_n - a) / 500., (idle_cycles - b) / 500.); a = idle_n; b = idle_cycles; } printf("[wj] motivo donde%s\n", l); where.clear(); }
}
#endif
