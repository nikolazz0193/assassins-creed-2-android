/*
 * core.c - guest register file, machine lock, dispatch, diagnostics,
 * host->guest calls, handle table and the shared sync primitive.
 */
#define _GNU_SOURCE
#include "tmrt.h"
#ifdef AC_LAZY_JIT
#include "ac_jit.h"
#endif
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sched.h>
#include <errno.h>
#define __USE_GNU 1
#include <dlfcn.h>
#include <unistd.h>

/* ------------------------------------------------ guest machine state */
#ifdef RECOMP_CPU_STRUCT
/* One state object per thread (see recomp_types.h). With RECOMP_CPU_TLS_SLOT the
 * lifted code finds it through a word of the thread control block; that word is
 * set the first time a thread takes the machine lock (tm_cpu_bind). */
#ifdef RECOMP_CPU_TLS_SLOT
static __thread recomp_cpu_t t_cpu __attribute__((aligned(64))) = RECOMP_CPU_INIT;
static __thread char t_cpu_bound;
void tm_cpu_bind(void) {
    if (t_cpu_bound) return;
    if (recomp_cpu_get()) TM_WARN("thread control block slot %d already holds %p", RECOMP_CPU_TLS_SLOT, (void *)recomp_cpu_get());
    recomp_cpu_set(&t_cpu);
    t_cpu_bound = 1;
}
#else
RECOMP_TLS recomp_cpu_t g_cpu = RECOMP_CPU_INIT;
void tm_cpu_bind(void) {}
#endif
#define t_holds (*(intptr_t *)&RECOMP_CPU->c_host[1])
#else
RECOMP_TLS uint32_t g_eax, g_ecx, g_edx, g_esp, g_ebx, g_esi, g_edi, g_ebp;
RECOMP_TLS int      g_fp_top;
RECOMP_TLS uint16_t g_fpu_cw = 0x027F;
RECOMP_TLS uint32_t g_fs_base, g_gs_base;
RECOMP_TLS uint64_t g_mm[8];
RECOMP_TLS V128     g_xmm[8];
RECOMP_TLS uint32_t g_mxcsr = 0x1F80;
RECOMP_TLS uint32_t g_cur_func;
RECOMP_TLS uint32_t g_icall_trace[ICALL_TRACE_SIZE];
RECOMP_TLS uint32_t g_icall_from[ICALL_TRACE_SIZE];
RECOMP_TLS uint32_t g_icall_trace_idx;
RECOMP_TLS uint32_t g_icall_count;
static __thread int t_holds;
void tm_cpu_bind(void) {}
#endif
uint16_t g_seg_cs = 0x23, g_seg_ds = 0x2B, g_seg_es = 0x2B, g_seg_fs = 0x53, g_seg_gs = 0x2B, g_seg_ss = 0x2B;
ptrdiff_t g_mem_base;
#ifdef RECOMP_TRACE
RECOMP_TLS uint32_t g_enter_trace[RECOMP_ENTER_SIZE];
RECOMP_TLS uint32_t g_enter_idx;
void recomp_trace_enter(uint32_t va) { g_enter_trace[g_enter_idx++ & (RECOMP_ENTER_SIZE - 1)] = va; }
#endif

volatile int g_guest_exit_requested;
int g_guest_exit_code;
tm_platform_hooks g_platform;

/* ------------------------------------------------ logging */
int tm_log_level = TM_LOG_INFO;
void (*tm_log_sink)(int level, const char *line);
void (*tm_status_sink)(const char *line);
void (*tm_fatal_hook)(const char *why);
static pthread_mutex_t g_log_mu = PTHREAD_MUTEX_INITIALIZER;

void tm_log(int level, const char *fmt, ...) {
    if (level > tm_log_level) return;
    char buf[2048];
    va_list ap; va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    pthread_mutex_lock(&g_log_mu);
    if (tm_log_sink) tm_log_sink(level, buf);
    else { fprintf(stderr, "[tm:%c:%u] %s\n", "EWIT"[level & 3], tm_thread_id(), buf); fflush(stderr); }
    pthread_mutex_unlock(&g_log_mu);
}

void tm_status(const char *fmt, ...) {
    char buf[512];
    va_list ap; va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    tm_log(TM_LOG_INFO, "STATUS %s", buf);
    if (tm_status_sink) tm_status_sink(buf);
}

void tm_dump_state(const char *why) {
    if (!tm_cpu_bound()) { TM_ERR("==== %s on a host thread without guest state ====", why); return; }
    TM_ERR("==== guest state (%s) thread %u ====", why, tm_thread_id());
    TM_ERR("eax=%08X ebx=%08X ecx=%08X edx=%08X esi=%08X edi=%08X ebp=%08X esp=%08X fs=%08X",
           g_eax, g_ebx, g_ecx, g_edx, g_esi, g_edi, g_ebp, g_esp, g_fs_base);
    TM_ERR("current function %08X, icalls %u", g_cur_func, g_icall_count);
    char line[1024]; int n = 0;
    uint32_t idx = g_icall_trace_idx;
    int shown = 0;
    for (int i = 1; i <= 24 && i <= (int)idx; i++) {
        uint32_t k = (idx - i) & (ICALL_TRACE_SIZE - 1);
        const char *nm = tm_import_name(g_icall_trace[k]);
        n += snprintf(line + n, sizeof line - n, " %08X<-%08X%s%s", g_icall_trace[k], g_icall_from[k], nm ? ":" : "", nm ? nm : "");
        if (++shown % 4 == 0 || n > 700) { TM_ERR("icall ring:%s", line); n = 0; line[0] = 0; }
    }
    if (n) TM_ERR("icall ring:%s", line);
    if (g_esp) {
        n = 0;
        for (int i = 0; i < 16; i++) {
            uint32_t va = g_esp + 4u * (uint32_t)i;
            if (tm_mem_readable(va, 4)) n += snprintf(line + n, sizeof line - n, " %08X", rd32(va));
            else n += snprintf(line + n, sizeof line - n, " ????????");
        }
        TM_ERR("stack:%s", line);
    }
    /* Dump the object each pointer register points at (first 20 dwords), to see
     * corrupted this/arrays at a crash. Guard every read with tm_mem_readable()
     * so unmapped guard pages (e.g. base - 16 at stack start) never SIGSEGV. */
    struct { const char *nm; uint32_t v; } ptrs[] = {{"ebx", g_ebx}, {"esi", g_esi}, {"edi", g_edi}, {"ecx", g_ecx}};
    for (unsigned p = 0; p < 4; p++) {
        uint32_t base = ptrs[p].v;
        if (base < 0x10000u || base >= 0xF0000000u || !tm_mem_readable(base, 4)) continue;
        n = 0;
        for (int i = 0; i < 20; i++) {
            uint32_t va = base + 4u * (uint32_t)i;
            if (tm_mem_readable(va, 4)) n += snprintf(line + n, sizeof line - n, " %08X", rd32(va));
            else n += snprintf(line + n, sizeof line - n, " ????????");
        }
        uint32_t h_sz  = (base >= 16u && tm_mem_readable(base - 16u, 4)) ? rd32(base - 16u) : 0;
        uint32_t h_cls = (base >= 12u && tm_mem_readable(base - 12u, 4)) ? rd32(base - 12u) : 0;
        uint32_t h_mg  = (base >= 8u  && tm_mem_readable(base - 8u,  4)) ? rd32(base - 8u)  : 0;
        TM_ERR("[%s=%08X] hdr{sz=%08X cls=%08X mg=%08X}:%s", ptrs[p].nm, base, h_sz, h_cls, h_mg, line);
    }
#ifdef RECOMP_TRACE
    n = 0;
    for (int i = 1; i <= 32; i++) n += snprintf(line + n, sizeof line - n, " %08X", g_enter_trace[(g_enter_idx - i) & (RECOMP_ENTER_SIZE - 1)]);
    TM_ERR("enter ring:%s", line);
#endif
}

void tm_fatal(const char *fmt, ...) {
    char buf[1024];
    va_list ap; va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    TM_ERR("FATAL: %s", buf);
    tm_status("Stopped: %s", buf);
    tm_dump_state(buf);
    fflush(stderr);
    /* The platform layer may keep the process alive to show the stop. */
    if (tm_fatal_hook) tm_fatal_hook(buf);
    _exit(70);
}

void recomp_unimpl(uint32_t va, const char *what) {
    tm_fatal("unimplemented x86 instruction at %08X: %s", va, what);
}

/* Collect mode (TM_ICALL_COLLECT=<path>): log every unresolved indirect target
 * to a file and continue (eax=0) instead of stopping, so one run surfaces all
 * functions the disassembler missed. They are then added to the catalog and the
 * code re-lifted once. Default (strict) stops with a diagnostic. */
void recomp_unresolved(const char *kind, uint32_t va, uint32_t from) {
    static FILE *collect; static pthread_mutex_t cmu = PTHREAD_MUTEX_INITIALIZER;
    static int checked;
    if (!checked) {
        pthread_mutex_lock(&cmu);
        if (!checked) { const char *p = getenv("TM_ICALL_COLLECT"); if (p) collect = fopen(p, "a"); checked = 1; }
        pthread_mutex_unlock(&cmu);
    }
    if (collect) {
        pthread_mutex_lock(&cmu);
        fprintf(collect, "%08X %08X %s\n", va, from, kind); fflush(collect);
        pthread_mutex_unlock(&cmu);
        g_eax = 0;
        return;
    }
    tm_fatal("%s to unresolved guest VA %08X from function %08X", kind, va, from);
}

/* Hook sites (config/hooks.txt -> RECOMP_HOOK(va) before that instruction, registers
   synced): handlers registered by the runtime (tm_hook_register); they may read and change
   the guest registers. */
#define MAX_HOOKS 128
static struct { uint32_t va; void (*fn)(uint32_t); } g_hooks[MAX_HOOKS];
static int g_nhooks;
void tm_hook_register(uint32_t va, void (*fn)(uint32_t)) {
    if (g_nhooks < MAX_HOOKS) { g_hooks[g_nhooks].va = va; g_hooks[g_nhooks].fn = fn; g_nhooks++; }
}
void recomp_hook(uint32_t va) {
    for (int i = 0; i < g_nhooks; i++) if (g_hooks[i].va == va) g_hooks[i].fn(va);
}
void recomp_dump_trace(const char *why) { tm_dump_state(why); }

/* ------------------------------------------------ dispatch */
#ifdef AC_LAZY_JIT
/* Lazy JIT mode: no AOT generated C tables are linked. */
const recomp_dispatch_entry_t recomp_dispatch_table[] = { { 0, NULL } };
const uint32_t recomp_dispatch_count = 0;
#endif
/* Extra dispatch table for functions added after the main catalog (indirect-only
 * targets the disassembler missed). Weak so a build without extras links. */
__attribute__((weak)) extern const recomp_dispatch_entry_t extra_recomp_dispatch_table[];
__attribute__((weak)) extern const uint32_t extra_recomp_dispatch_count;
static recomp_func_t lookup_table(const recomp_dispatch_entry_t *t, uint32_t n, uint32_t va) {
    uint32_t lo = 0, hi = n;
    while (lo < hi) { uint32_t mid = (lo + hi) >> 1; uint32_t a = t[mid].address;
        if (a == va) return t[mid].func; if (a < va) lo = mid + 1; else hi = mid; }
    return NULL;
}
/* Lifted bundled DLLs. Weak: a build without a module still links, and the
 * main image's imports of that DLL then stop with "unimplemented import". */
#define TM_WEAK_MODULE(pfx) \
    __attribute__((weak)) extern const recomp_dispatch_entry_t pfx##_recomp_dispatch_table[]; \
    __attribute__((weak)) extern const uint32_t pfx##_recomp_dispatch_count;
/* binkw32.dll (Bink video, the game's own copy) is lifted at its preferred base; its exports
 * replace the stubs of runtime/src/ac_bink.c when the module is linked in. */
TM_WEAK_MODULE(bk)
const tm_lifted_module tm_lifted_modules[] = {
    { "binkw32.dll", 0x18000000u, bk_recomp_dispatch_table, &bk_recomp_dispatch_count },
    { NULL, 0, NULL, NULL }
};

static recomp_func_t lookup_slow(uint32_t va) {
    recomp_func_t f = lookup_table(recomp_dispatch_table, recomp_dispatch_count, va);
    if (f) return f;
    if (&extra_recomp_dispatch_count && extra_recomp_dispatch_table) {
        f = lookup_table(extra_recomp_dispatch_table, extra_recomp_dispatch_count, va);
        if (f) return f;
    }
    for (const tm_lifted_module *m = tm_lifted_modules; m->dll; m++)
        if (m->count && m->table && va >= m->base && va - m->base < 0x00100000u)
            return lookup_table(m->table, *m->count, va);
    return NULL;
}

/* Indirect calls are frequent (every virtual call, every import), and a binary
 * search over ~200k entries misses the cache at most of its 18 steps. One open-
 * addressing hash table over all dispatch tables answers in one or two probes.
 * Main-table entries are inserted first, so on a duplicate VA they win, as in
 * the search order above. */
static recomp_dispatch_entry_t *g_disp_hash;
static uint32_t g_disp_mask;
static pthread_once_t g_disp_once = PTHREAD_ONCE_INIT;
static inline uint32_t disp_slot(uint32_t va) { return (va * 0x9E3779B1u) >> 12; }
static void disp_insert(const recomp_dispatch_entry_t *t, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        if (!t[i].func || !t[i].address) continue;
        uint32_t h = disp_slot(t[i].address) & g_disp_mask;
        while (g_disp_hash[h].func && g_disp_hash[h].address != t[i].address) h = (h + 1) & g_disp_mask;
        if (!g_disp_hash[h].func) g_disp_hash[h] = t[i];
    }
}
static void disp_build(void) {
    uint32_t n = recomp_dispatch_count;
    if (&extra_recomp_dispatch_count && extra_recomp_dispatch_table) n += extra_recomp_dispatch_count;
    for (const tm_lifted_module *m = tm_lifted_modules; m->dll; m++) if (m->count && m->table) n += *m->count;
    uint32_t cap = 1024;
    while (cap < n * 2u + 16u) cap <<= 1;
    recomp_dispatch_entry_t *h = calloc(cap, sizeof *h);
    if (!h) return;                               /* lookups stay on the binary search */
    g_disp_hash = h; g_disp_mask = cap - 1;
    disp_insert(recomp_dispatch_table, recomp_dispatch_count);
    if (&extra_recomp_dispatch_count && extra_recomp_dispatch_table) disp_insert(extra_recomp_dispatch_table, extra_recomp_dispatch_count);
    for (const tm_lifted_module *m = tm_lifted_modules; m->dll; m++) if (m->count && m->table) disp_insert(m->table, *m->count);
}

recomp_func_t recomp_lookup(uint32_t va) {
    if (__builtin_expect(!g_disp_hash, 0)) {
        pthread_once(&g_disp_once, disp_build);
        if (!g_disp_hash) return lookup_slow(va);
    }
    uint32_t h = disp_slot(va) & g_disp_mask;
    for (;;) {
        const recomp_dispatch_entry_t *e = &g_disp_hash[h];
        if (e->address == va && e->func) return e->func;
        if (!e->func) return NULL;
        h = (h + 1) & g_disp_mask;
    }
}

/* Manual overrides: host replacements for specific guest functions (native shims). */
#define TM_MAX_OVERRIDES 256
static struct { uint32_t va; tm_shim_fn fn; } g_overrides[TM_MAX_OVERRIDES];
static int g_override_count;
/* Every indirect call asks whether its target is overridden; a 4096-bit filter over the
   override addresses answers "no" without scanning the list (2-3 % of the main thread). */
static uint64_t g_override_bloom[64];
#define OVR_BIT(va) (((va) >> 2) & 4095u)
void tm_add_override(uint32_t va, tm_shim_fn fn) {
    if (g_override_count < TM_MAX_OVERRIDES) {
        g_overrides[g_override_count].va = va; g_overrides[g_override_count].fn = fn; g_override_count++;
        g_override_bloom[OVR_BIT(va) >> 6] |= 1ull << (OVR_BIT(va) & 63);
        extern void ac_ic_cache_clear(void);
        ac_ic_cache_clear();
    }
}
recomp_shim_t recomp_lookup_manual(uint32_t va) {
    for (int i = 0; i < g_override_count; i++) if (g_overrides[i].va == va) return g_overrides[i].fn;
    return NULL;
}

/* The single resolver behind RECOMP_FAST_DISPATCH. Import bridges live in their
 * own address range, so they are recognised without touching the tables. */
/* An import called from a free region (see tm_free_region): the shim runs under
 * the machine lock like every other shim. */
#ifdef RECOMP_CPU_STRUCT
#define t_pending_shim (*(tm_shim_fn *)&RECOMP_CPU->c_host[2])
#else
static __thread tm_shim_fn t_pending_shim;
#endif
static void shim_relocked(void) {
    tm_shim_fn f = t_pending_shim;
    tm_machine_lock();
    f();
    tm_machine_unlock();
}
#ifdef RECOMP_REG_ABI
static inline uintptr_t shim_for_caller_tagged(uintptr_t t) {
    if ((t & 1u) && __builtin_expect(!t_holds, 0)) {
        t_pending_shim = (tm_shim_fn)(t & ~(uintptr_t)1);
        return (uintptr_t)shim_relocked | 1u;
    }
    return t;
}
#else
static inline recomp_func_t import_for_caller(recomp_func_t f) {
    if (f && __builtin_expect(!t_holds, 0)) { t_pending_shim = f; return shim_relocked; }
    return f;
}
#endif
/* Direct-mapped L1 cache for indirect targets (2048 entries = 32 KB, fits L1d;
 * g_disp_hash is 4 MB and misses L1/L2 on random virtual calls). Hidden visibility
 * allows lifted code (RECOMP_FAST_CALLS) to probe it inline via adrp+add without GOT. */
#define IC_CACHE_BITS 11
#define IC_CACHE_SIZE (1u << IC_CACHE_BITS)
#ifdef RECOMP_REG_ABI
typedef struct { uint32_t va; uintptr_t tagged; } ac_ic_entry_t;
#else
typedef struct { uint32_t va; recomp_func_t fn; } ac_ic_entry_t;
#endif
__attribute__((visibility("hidden"))) ac_ic_entry_t ac_ic_cache[IC_CACHE_SIZE];
void ac_ic_cache_clear(void) { memset(ac_ic_cache, 0, sizeof ac_ic_cache); }
static inline uint32_t ic_slot(uint32_t va) { return ((va >> 4) ^ (va >> 13)) & (IC_CACHE_SIZE - 1u); }

#if defined(RECOMP_X87_WINDOW) && defined(RECOMP_CPU_STRUCT)
/* Out-of-line cold x87 window recentre (keeps sp & 7 unchanged so _fp_top = 128 - c_fp_sp). */
#if defined(__aarch64__) && defined(__clang__)
__attribute__((visibility("hidden"), cold, noinline, preserve_most))
#else
__attribute__((visibility("hidden"), cold, noinline))
#endif
void ac_fp_recentre(recomp_cpu_t *c) {
    int to = ((RECOMP_X87_SLOTS / 2 - 4) & ~7) | (c->c_fp_sp & 7);
    memmove(&c->c_st_win[to], &c->c_st_win[c->c_fp_sp], 8 * sizeof(double));
    memmove(&c->c_st_i64_win[to], &c->c_st_i64_win[c->c_fp_sp], 8 * sizeof(int64_t));
    c->c_fp_sp = to;
}
#endif

#ifdef RECOMP_CPU_STRUCT
#if defined(__aarch64__) && defined(RECOMP_FIXED_BASE) && defined(RECOMP_REG_ABI)
_Static_assert(offsetof(recomp_cpu_t, c_eax) == 0 && offsetof(recomp_cpu_t, c_ecx) == 4 &&
               offsetof(recomp_cpu_t, c_edx) == 8 && offsetof(recomp_cpu_t, c_esp) == 12 &&
               offsetof(recomp_cpu_t, c_ebx) == 16 && offsetof(recomp_cpu_t, c_esi) == 20 &&
               offsetof(recomp_cpu_t, c_edi) == 24 && offsetof(recomp_cpu_t, c_ebp) == 28,
               "recomp_cpu_t GPR layout must match RECOMP_REG_ABI");
__attribute__((naked)) void ac_call_lifted(recomp_func_t fn, recomp_cpu_t *cpu, uintptr_t mb) {
    __asm__ volatile(
        "stp x29, x30, [sp, #-32]!\n\t"
        "stp x27, x28, [sp, #16]\n\t"
        "mov x29, sp\n\t"
        "mov x9, x0\n\t"
        "mov x28, x1\n\t"
        "mov x27, x2\n\t"
        "ldp w0, w1, [x28, #0]\n\t"
        "ldp w2, w3, [x28, #8]\n\t"
        "ldp w4, w5, [x28, #16]\n\t"
        "ldp w6, w7, [x28, #24]\n\t"
        "blr x9\n\t"
        "stp q0, q1, [x28, #0]\n\t"
        "ldp x27, x28, [sp, #16]\n\t"
        "ldp x29, x30, [sp], #32\n\t"
        "ret\n\t"
    );
}
#elif defined(__aarch64__) && defined(RECOMP_FIXED_BASE)
__attribute__((naked)) void ac_call_lifted(recomp_func_t fn, recomp_cpu_t *cpu, uintptr_t mb) {
    __asm__ volatile(
        "stp x29, x30, [sp, #-32]!\n\t"
        "stp x27, x28, [sp, #16]\n\t"
        "mov x29, sp\n\t"
        "mov x28, x1\n\t"
        "mov x27, x2\n\t"
        "blr x0\n\t"
        "ldp x27, x28, [sp, #16]\n\t"
        "ldp x29, x30, [sp], #32\n\t"
        "ret\n\t"
    );
}
#elif defined(RECOMP_REG_ABI)
void ac_call_lifted(recomp_func_t fn, recomp_cpu_t *cpu, uintptr_t mb) {
    (void)mb;
    recomp_regs_t r = fn(cpu->c_eax, cpu->c_ecx, cpu->c_edx, cpu->c_esp,
                         cpu->c_ebx, cpu->c_esi, cpu->c_edi, cpu->c_ebp);
    cpu->c_eax = r.lo[0]; cpu->c_ecx = r.lo[1]; cpu->c_edx = r.lo[2]; cpu->c_esp = r.lo[3];
    cpu->c_ebx = r.hi[0]; cpu->c_esi = r.hi[1]; cpu->c_edi = r.hi[2]; cpu->c_ebp = r.hi[3];
}
#else
void ac_call_lifted(recomp_func_t fn, recomp_cpu_t *cpu, uintptr_t mb) { (void)cpu; (void)mb; fn(); }
#endif
#endif

#ifdef RECOMP_REG_ABI
/* Out-of-line bridge from RECOMP_REG_ABI lifted code to a native void(void) host shim.
 * Hidden visibility eliminates @plt indirection; on ARM64+RECOMP_FIXED_BASE the naked
 * trampoline uses x28 directly (no mrs TPIDR_EL0) and returns v0,v1 via a single ldp q0,q1. */
#if defined(__aarch64__) && defined(RECOMP_FIXED_BASE)
__attribute__((visibility("hidden"), naked))
recomp_regs_t ac_call_shim_reg(uint32_t a, uint32_t c, uint32_t d, uint32_t sp,
                               uint32_t b, uint32_t si, uint32_t di, uint32_t bp,
                               recomp_shim_t fn) {
    __asm__ volatile(
        "ldr x9, [sp]\n\t"
        "stp x29, x30, [sp, #-16]!\n\t"
        "mov x29, sp\n\t"
        "stp w0, w1, [x28, #0]\n\t"
        "stp w2, w3, [x28, #8]\n\t"
        "stp w4, w5, [x28, #16]\n\t"
        "stp w6, w7, [x28, #24]\n\t"
        "blr x9\n\t"
        "ldp q0, q1, [x28, #0]\n\t"
        "ldp x29, x30, [sp], #16\n\t"
        "ret\n\t"
    );
}
#else
__attribute__((visibility("hidden")))
recomp_regs_t ac_call_shim_reg(uint32_t a, uint32_t c, uint32_t d, uint32_t sp,
                               uint32_t b, uint32_t si, uint32_t di, uint32_t bp,
                               recomp_shim_t fn) {
    recomp_cpu_t *cpu = RECOMP_CPU_GLOBAL;
    cpu->c_eax = a; cpu->c_ecx = c; cpu->c_edx = d; cpu->c_esp = sp;
    cpu->c_ebx = b; cpu->c_esi = si; cpu->c_edi = di; cpu->c_ebp = bp;
    fn();
    recomp_regs_t r;
    r.lo = (recomp_v4u32){ cpu->c_eax, cpu->c_ecx, cpu->c_edx, cpu->c_esp };
    r.hi = (recomp_v4u32){ cpu->c_ebx, cpu->c_esi, cpu->c_edi, cpu->c_ebp };
    return r;
}
#endif

__attribute__((visibility("hidden"))) uintptr_t ac_resolve_tagged(uint32_t va) {
    uintptr_t t;
