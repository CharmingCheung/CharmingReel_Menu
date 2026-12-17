#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jit_policy.h"

static int mock_tagging_active = 0;
static int mock_mallopt_succeeds = 0;
static int mock_mallopt_calls = 0;
static int mock_fail_after = -1;
static int mock_alloc_count = 0;
static int mock_free_count = 0;

static void reset_mocks(int tagging_active, int mallopt_succeeds, int fail_after) {
    mock_tagging_active = tagging_active;
    mock_mallopt_succeeds = mallopt_succeeds;
    mock_mallopt_calls = 0;
    mock_fail_after = fail_after;
    mock_alloc_count = 0;
    mock_free_count = 0;
}

static int mock_disable_tagging(void) {
    mock_mallopt_calls++;
    if (mock_mallopt_succeeds) {
        mock_tagging_active = 0;
        return 1;
    }
    return 0;
}

#if UINTPTR_MAX > 0xffffffffULL
static int mock_disable_tagging_ineffective(void) {
    mock_mallopt_calls++;
    return 1;
}
#endif

static void *mock_alloc(size_t size) {
    (void)size;
    if (mock_fail_after >= 0 && mock_alloc_count >= mock_fail_after) {
        return NULL;
    }
    mock_alloc_count++;
    uintptr_t base = (uintptr_t)0x00100000U + (uintptr_t)(mock_alloc_count * 0x1000U);
#if UINTPTR_MAX > 0xffffffffULL
    if (mock_tagging_active) {
        base |= ((uintptr_t)0xb4ULL << 56);
    }
#endif
    return (void *)base;
}

static void mock_free(void *ptr) {
    assert(ptr != NULL);
    mock_free_count++;
}

int main(void) {
    struct jit_policy_result res = {0};

    /* 1. 32-bit architectures never have 64-bit top-byte pointer tags. */
    reset_mocks(1, 0, -1);
    assert(jit_policy_decide(0, mock_disable_tagging, mock_alloc, mock_free, &res) == 1);
    assert(res.enable_c1_jit == 1);
    assert(mock_mallopt_calls == 0);
    assert(mock_alloc_count == 0);

    /* 2. 64-bit untagged heap (Android <= 10, e.g. SHIELD TV Pro Android 9). */
    reset_mocks(0, 0, -1);
    assert(jit_policy_decide(1, mock_disable_tagging, mock_alloc, mock_free, &res) == 1);
    assert(res.enable_c1_jit == 1);
    assert(res.tagging_disabled_by_mallopt == 0);
    assert(res.tagged_pointer_observed == 0);
    assert(res.probe_alloc_failed == 0);
    assert(mock_mallopt_calls == 1);
    assert(mock_alloc_count == 7 && mock_free_count == 7);

    /* 3. 64-bit Android 12+ where per-process mallopt disables Scudo heap tagging. */
    reset_mocks(1, 1, -1);
    assert(jit_policy_decide(1, mock_disable_tagging, mock_alloc, mock_free, &res) == 1);
    assert(res.enable_c1_jit == 1);
    assert(res.tagging_disabled_by_mallopt == 1);
    assert(res.tagged_pointer_observed == 0);
    assert(mock_mallopt_calls == 1);
    assert(mock_alloc_count == 7 && mock_free_count == 7);

#if UINTPTR_MAX > 0xffffffffULL
    /* 4. 64-bit Android 11 (API 30): mallopt unavailable, tagged pointers remain active -> -Xint. */
    reset_mocks(1, 0, -1);
    assert(jit_policy_decide(1, mock_disable_tagging, mock_alloc, mock_free, &res) == 0);
    assert(res.enable_c1_jit == 0);
    assert(res.tagging_disabled_by_mallopt == 0);
    assert(res.tagged_pointer_observed == 1);
    assert(mock_alloc_count == 7 && mock_free_count == 7);

    /* 5. Defense in depth: even if mallopt returns 1, observed top-byte tag still forces -Xint. */
    reset_mocks(1, 1, -1);
    assert(jit_policy_decide(1, mock_disable_tagging_ineffective, mock_alloc, mock_free, &res) == 0);
    assert(res.enable_c1_jit == 0);
    assert(res.tagging_disabled_by_mallopt == 1);
    assert(res.tagged_pointer_observed == 1);
    assert(mock_alloc_count == 7 && mock_free_count == 7);
#endif

    /* 6. Allocation failure during probe fails closed to interpreter mode. */
    reset_mocks(0, 0, 3);
    assert(jit_policy_decide(1, mock_disable_tagging, mock_alloc, mock_free, &res) == 0);
    assert(res.enable_c1_jit == 0);
    assert(res.probe_alloc_failed == 1);
    assert(mock_alloc_count == 3 && mock_free_count == 3);

    /* 7. Environment application: C1 mode sets BDJ_JVM_C1_ONLY and leaves DISABLE_JIT unset. */
    assert(unsetenv("BDJ_JVM_DISABLE_JIT") == 0);
    assert(unsetenv("BDJ_JVM_C1_ONLY") == 0);
    res = (struct jit_policy_result){ .enable_c1_jit = 1 };
    assert(jit_policy_apply_env(&res) == 0);
    assert(getenv("BDJ_JVM_DISABLE_JIT") == NULL);
    assert(getenv("BDJ_JVM_C1_ONLY") != NULL && strcmp(getenv("BDJ_JVM_C1_ONLY"), "1") == 0);

    /* 8. Interpreter fallback sets BDJ_JVM_DISABLE_JIT=1 and clears BDJ_JVM_C1_ONLY. */
    res = (struct jit_policy_result){ .enable_c1_jit = 0 };
    assert(jit_policy_apply_env(&res) == 0);
    assert(getenv("BDJ_JVM_DISABLE_JIT") != NULL && strcmp(getenv("BDJ_JVM_DISABLE_JIT"), "1") == 0);
    assert(getenv("BDJ_JVM_C1_ONLY") == NULL);

    /* 9. Pre-existing BDJ_JVM_DISABLE_JIT override is respected and clears C1 flag. */
    assert(setenv("BDJ_JVM_DISABLE_JIT", "1", 1) == 0);
    assert(setenv("BDJ_JVM_C1_ONLY", "1", 1) == 0);
    assert(jit_policy_configure(&res) == 0);
    assert(res.forced_interpreter == 1);
    assert(res.enable_c1_jit == 0);
    assert(getenv("BDJ_JVM_DISABLE_JIT") != NULL);
    assert(getenv("BDJ_JVM_C1_ONLY") == NULL);

    /* 10. Real malloc/free probe smoke test. */
    assert(unsetenv("BDJ_JVM_DISABLE_JIT") == 0);
    assert(unsetenv("BDJ_JVM_C1_ONLY") == 0);
    assert(jit_policy_configure(&res) == 0);
    assert(res.probe_alloc_failed == 0);
    assert(res.forced_interpreter == 0);

    puts("PASS: jit_policy_test");
    return 0;
}
