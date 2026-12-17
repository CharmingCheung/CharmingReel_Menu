#ifndef CHARMING_BDJ_JIT_POLICY_H
#define CHARMING_BDJ_JIT_POLICY_H

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

#if defined(__ANDROID__) && defined(__aarch64__)
#include <dlfcn.h>
#endif

/* Bionic Scudo heap tagging control (introduced in Android 12 / API 31).
 * Resolved dynamically via dlsym so the binary remains API 24 symbol clean. */
#define BDJ_M_BIONIC_SET_HEAP_TAGGING_LEVEL (-204)
#define BDJ_M_HEAP_TAGGING_LEVEL_NONE 0

struct jit_policy_result {
    int enable_c1_jit;
    int tagging_disabled_by_mallopt;
    int tagged_pointer_observed;
    int probe_alloc_failed;
    int forced_interpreter;
};

static inline int jit_pointer_has_tag(uintptr_t address) {
    if (sizeof(uintptr_t) < 8) return 0;
    return (((uint64_t)address) >> 56) != 0;
}

static inline int jit_disable_bionic_heap_tagging(void) {
#if defined(__ANDROID__) && defined(__aarch64__)
    int (*mallopt_fn)(int, int) = NULL;
    *(void **)(&mallopt_fn) = dlsym(RTLD_DEFAULT, "mallopt");
    if (!mallopt_fn) return 0;
    return mallopt_fn(BDJ_M_BIONIC_SET_HEAP_TAGGING_LEVEL, BDJ_M_HEAP_TAGGING_LEVEL_NONE) == 1 ? 1 : 0;
#else
    return 0;
#endif
}

static inline int jit_probe_heap_tagging(void *(*alloc_fn)(size_t), void (*free_fn)(void *), int *alloc_failed) {
    /* Cover Scudo primary and secondary size classes, including CompiledICHolder (~32-64B). */
    static const size_t probe_sizes[] = { 24, 48, 96, 256, 1024, 4096, 16384 };
    enum { probe_count = (int)(sizeof(probe_sizes) / sizeof(probe_sizes[0])) };
    void *blocks[probe_count];
    int tagged = 0;
    int failed = 0;

    for (int i = 0; i < probe_count; i++) {
        blocks[i] = alloc_fn ? alloc_fn(probe_sizes[i]) : NULL;
        if (!blocks[i]) {
            failed = 1;
            continue;
        }
        /* Keep pointer observation opaque to prevent dead-store/elision under -O2. */
        volatile uintptr_t observed = (uintptr_t)blocks[i];
        if (jit_pointer_has_tag(observed)) {
            tagged = 1;
        }
    }
    for (int i = 0; i < probe_count; i++) {
        if (blocks[i] && free_fn) {
            free_fn(blocks[i]);
        }
    }
    if (alloc_failed) *alloc_failed = failed;
    return tagged;
}

static inline int jit_policy_decide(
    int is_64bit_ptr,
    int (*disable_tagging)(void),
    void *(*alloc_fn)(size_t),
    void (*free_fn)(void *),
    struct jit_policy_result *out
) {
    struct jit_policy_result result = {0};
    if (!is_64bit_ptr) {
        result.enable_c1_jit = 1;
    } else {
        if (disable_tagging) {
            result.tagging_disabled_by_mallopt = disable_tagging() ? 1 : 0;
        }
        result.tagged_pointer_observed = jit_probe_heap_tagging(alloc_fn, free_fn, &result.probe_alloc_failed);
        result.enable_c1_jit = (!result.probe_alloc_failed && !result.tagged_pointer_observed) ? 1 : 0;
    }
    if (out) *out = result;
    return result.enable_c1_jit;
}

static inline int jit_policy_apply_env(struct jit_policy_result *policy) {
    if (!policy) return -1;
    if (getenv("BDJ_JVM_DISABLE_JIT") != NULL) {
        policy->enable_c1_jit = 0;
        policy->forced_interpreter = 1;
        return unsetenv("BDJ_JVM_C1_ONLY") == 0 ? 0 : -1;
    }
    if (policy->enable_c1_jit) {
        if (unsetenv("BDJ_JVM_DISABLE_JIT") != 0) return -1;
        if (setenv("BDJ_JVM_C1_ONLY", "1", 1) != 0) return -1;
    } else {
        if (unsetenv("BDJ_JVM_C1_ONLY") != 0) return -1;
        if (setenv("BDJ_JVM_DISABLE_JIT", "1", 1) != 0) return -1;
    }
    return 0;
}

static inline int jit_policy_configure(struct jit_policy_result *out) {
    struct jit_policy_result policy = {0};
    if (getenv("BDJ_JVM_DISABLE_JIT") != NULL) {
        policy.forced_interpreter = 1;
        if (unsetenv("BDJ_JVM_C1_ONLY") != 0) return -1;
        if (out) *out = policy;
        return 0;
    }
    jit_policy_decide(sizeof(uintptr_t) >= 8, jit_disable_bionic_heap_tagging, malloc, free, &policy);
    if (jit_policy_apply_env(&policy) != 0) return -1;
    if (out) *out = policy;
    return 0;
}

#endif
