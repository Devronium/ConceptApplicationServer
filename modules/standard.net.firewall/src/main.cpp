//------------ standard header -----------------------------------//
#include "stdlibrary.h"
//------------ end of standard header ----------------------------//
#include "library.h"
#include <atomic>

#define QUEUE_LOCK(sm)      while (sm.test_and_set(std::memory_order_acquire)) { }
#define QUEUE_UNLOCK(sm)    sm.clear(std::memory_order_release);
#define QUEUE_DONE(sm)
#define QUEUE_CREATE(sm)
#define QUEUE_SEMAPHORE     std::atomic_flag

#include "firewall.c"

struct firewall_container *firewall = NULL;
QUEUE_SEMAPHORE semaphore = ATOMIC_FLAG_INIT;

// Every access to the global "firewall" pointer and to the container
// content MUST happen between FIREWALL_LOCK and FIREWALL_UNLOCK.
// Never "return" between them.
#define FIREWALL_LOCK                                                           \
    QUEUE_LOCK(semaphore);                                                      \
    if (!firewall)                                                              \
        firewall = firewall_init(4 * 60, 3600 * 4, 2, 10, 200);

#define FIREWALL_UNLOCK                                                         \
    QUEUE_UNLOCK(semaphore);
//---------------------------------------------------------------------------
CONCEPT_DLL_API ON_CREATE_CONTEXT MANAGEMENT_PARAMETERS {
    QUEUE_CREATE(semaphore);
    return 0;
}
//---------------------------------------------------------------------------
CONCEPT_DLL_API ON_DESTROY_CONTEXT MANAGEMENT_PARAMETERS {
    if (!HANDLER) {
        QUEUE_LOCK(semaphore);
        if (firewall) {
            firewall_free(firewall);
            firewall = NULL;
        }
        QUEUE_UNLOCK(semaphore);

        QUEUE_DONE(semaphore);
    }
    return 0;
}
//---------------------------------------------------------------------------
CONCEPT_FUNCTION_IMPL(firewall_is_blocked, 1)
    T_STRING(firewall_is_blocked, 0)

    int e = -1;

    FIREWALL_LOCK;
    if (firewall)
        e = firewall_is_blocked(firewall, PARAM(0));
    FIREWALL_UNLOCK;

    RETURN_NUMBER(e);
END_IMPL
//---------------------------------------------------------------------------
CONCEPT_FUNCTION_IMPL_MINMAX_PARAMS(firewall_light_block, 1, 2)
    T_STRING(firewall_light_block, 0)

    int counter = 1;
    if (PARAMETERS_COUNT > 1) {
        T_NUMBER(firewall_light_block, 1)
        counter = PARAM_INT(1);
        if (counter <= 0)
            counter = 1;
    }

    int e = -1;

    FIREWALL_LOCK;
    if (firewall)
        e = firewall_light_block(firewall, PARAM(0), counter);
    FIREWALL_UNLOCK;

    RETURN_NUMBER(e);
END_IMPL
//---------------------------------------------------------------------------
CONCEPT_FUNCTION_IMPL_MINMAX_PARAMS(firewall_heavy_block, 1, 2)
    T_STRING(firewall_heavy_block, 0)

    int counter = 1;
    if (PARAMETERS_COUNT > 1) {
        T_NUMBER(firewall_heavy_block, 1)
        counter = PARAM_INT(1);
        if (counter <= 0)
            counter = 1;
    }

    int e = -1;

    FIREWALL_LOCK;
    if (firewall)
        e = firewall_heavy_block(firewall, PARAM(0), counter);
    FIREWALL_UNLOCK;

    RETURN_NUMBER(e);
END_IMPL
//---------------------------------------------------------------------------
CONCEPT_FUNCTION_IMPL(firewall_always_block, 1)
    T_STRING(firewall_always_block, 0)

    int e = -1;

    FIREWALL_LOCK;
    if (firewall)
        e = firewall_always_block(firewall, PARAM(0));
    FIREWALL_UNLOCK;

    RETURN_NUMBER(e);
END_IMPL
//---------------------------------------------------------------------------
CONCEPT_FUNCTION_IMPL(firewall_inc_request_count, 1)
    T_STRING(firewall_inc_request_count, 0)

    int e = -1;

    FIREWALL_LOCK;
    if (firewall)
        e = firewall_inc_request_count(firewall, PARAM(0));
    FIREWALL_UNLOCK;

    RETURN_NUMBER(e);
END_IMPL
//---------------------------------------------------------------------------
CONCEPT_FUNCTION_IMPL_MINMAX_PARAMS(firewall_flag, 1, 2)
    T_STRING(firewall_flag, 0)

    int counter = 1;
    if (PARAMETERS_COUNT > 1) {
        T_NUMBER(firewall_flag, 1)
        counter = PARAM_INT(1);
    }

    int e = -1;

    FIREWALL_LOCK;
    if (firewall)
        e = firewall_flag(firewall, PARAM(0), counter);
    FIREWALL_UNLOCK;

    RETURN_NUMBER(e);
END_IMPL
//---------------------------------------------------------------------------
CONCEPT_FUNCTION_IMPL(firewall_is_flagged, 1)
    T_STRING(firewall_is_flagged, 0)

    int e = -1;

    FIREWALL_LOCK;
    if (firewall)
        e = firewall_is_flagged(firewall, PARAM(0));
    FIREWALL_UNLOCK;

    RETURN_NUMBER(e);
END_IMPL
//---------------------------------------------------------------------------
CONCEPT_FUNCTION_IMPL(firewall_reset, 0)
    QUEUE_LOCK(semaphore);
    if (firewall) {
        firewall_free(firewall);
        firewall = NULL;
    }
    QUEUE_UNLOCK(semaphore);

    RETURN_NUMBER(0);
END_IMPL
//---------------------------------------------------------------------------
CONCEPT_FUNCTION_IMPL(firewall_set_light_threshold, 1)
    T_NUMBER(firewall_set_light_threshold, 0)

    int value = PARAM_INT(0);
    if (value < 0)
        value = 0;      // 0 => default

    FIREWALL_LOCK;
    firewall_set_light_threshold(firewall, (uint32_t)value);
    FIREWALL_UNLOCK;

    RETURN_NUMBER(0);
END_IMPL
//---------------------------------------------------------------------------
CONCEPT_FUNCTION_IMPL(firewall_set_heavy_threshold, 1)
    T_NUMBER(firewall_set_heavy_threshold, 0)

    int value = PARAM_INT(0);
    if (value < 0)
        value = 0;

    FIREWALL_LOCK;
    firewall_set_heavy_threshold(firewall, (uint32_t)value);
    FIREWALL_UNLOCK;

    RETURN_NUMBER(0);
END_IMPL
//---------------------------------------------------------------------------
CONCEPT_FUNCTION_IMPL(firewall_set_light_timeout, 1)
    T_NUMBER(firewall_set_light_timeout, 0)

    int value = PARAM_INT(0);
    if (value < 0)
        value = 0;

    FIREWALL_LOCK;
    firewall_set_light_timeout(firewall, (uint32_t)value);
    FIREWALL_UNLOCK;

    RETURN_NUMBER(0);
END_IMPL
//---------------------------------------------------------------------------
CONCEPT_FUNCTION_IMPL(firewall_set_heavy_timeout, 1)
    T_NUMBER(firewall_set_heavy_timeout, 0)

    int value = PARAM_INT(0);
    if (value < 0)
        value = 0;

    FIREWALL_LOCK;
    firewall_set_heavy_timeout(firewall, (uint32_t)value);
    FIREWALL_UNLOCK;

    RETURN_NUMBER(0);
END_IMPL
//---------------------------------------------------------------------------
CONCEPT_FUNCTION_IMPL(firewall_set_requests_per_minute_threshold, 1)
    T_NUMBER(firewall_set_requests_per_minute_threshold, 0)

    int value = PARAM_INT(0);
    if (value < 0)
        value = 0;

    FIREWALL_LOCK;
    firewall_set_requests_per_minute_threshold(firewall, (uint32_t)value);
    FIREWALL_UNLOCK;

    RETURN_NUMBER(0);
END_IMPL
//---------------------------------------------------------------------------
