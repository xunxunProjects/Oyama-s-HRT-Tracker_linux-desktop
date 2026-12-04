/*
 * Small behavioural tests for the C99 PK core.
 *
 * These are intentionally independent of the TypeScript implementation. The
 * numerical cross-check against the upstream model lives in tools/compare.
 */
#include <errno.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "oyama/pk.h"

extern void *__real_malloc(size_t size);
static long malloc_fail_at = -1;
static long malloc_calls = 0;
static int malloc_failed = 0;

void *__wrap_malloc(size_t size)
{
    if (malloc_fail_at >= 0) {
        if (malloc_calls == malloc_fail_at) {
            malloc_failed = 1;
            malloc_fail_at = -1;
            errno = ENOMEM;
            return NULL;
        }
        malloc_calls++;
    }
    return __real_malloc(size);
}

#define CHECK(cond)                                                                     \
    do {                                                                                \
        if (!(cond)) {                                                                  \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);             \
            return 1;                                                                   \
        }                                                                               \
    } while (0)

#define CHECK_NEAR(actual, expected, tolerance)                                         \
    do {                                                                                \
        const double _a = (actual);                                                     \
        const double _e = (expected);                                                   \
        const double _t = (tolerance);                                                  \
        const double _d = fabs(_a - _e);                                                \
        const double _limit = _t * (fabs(_e) > 1.0 ? fabs(_e) : 1.0);                   \
        if (!(_d <= _limit)) {                                                          \
            fprintf(stderr, "FAIL %s:%d: %s = %.17g, expected %.17g (tol %.3g)\n",      \
                    __FILE__, __LINE__, #actual, _a, _e, _t);                           \
            return 1;                                                                   \
        }                                                                               \
    } while (0)

static const double NOW_H = 480000.0;
static const double HOURS_PER_YEAR = 365.2425 * 24.0;

static oyama_pk_dose oral_e2(double dose_mg, double time_h)
{
    oyama_pk_dose d;
    memset(&d, 0, sizeof d);
    d.id = "oral-e2";
    d.route = OYAMA_PK_ROUTE_ORAL;
    d.ester = OYAMA_PK_ESTER_E2;
    d.time_h = time_h;
    d.dose_mg = dose_mg;
    return d;
}

static oyama_pk_dose sublingual_e2(double dose_mg, double time_h,
                                   oyama_pk_ester ester)
{
    oyama_pk_dose d;
    memset(&d, 0, sizeof d);
    d.id = "sublingual-e2";
    d.route = OYAMA_PK_ROUTE_SUBLINGUAL;
    d.ester = ester;
    d.time_h = time_h;
    d.dose_mg = dose_mg;
    return d;
}

static double age_time_h(int birth_year, double age_years)
{
    return (birth_year + 0.5 + age_years - 1970.0) * HOURS_PER_YEAR;
}

static int test_empty_history(void)
{
    oyama_pk_request req;
    oyama_pk_result out;
    double t[8], total[8], e2[8], cpa[8], tt[8];

    memset(&req, 0, sizeof req);
    req.body_weight_kg = 70.0;
    req.now_h = NOW_H;

    memset(&out, 0, sizeof out);
    out.time_h = t;
    out.conc_pg_ml = total;
    out.conc_pg_ml_e2 = e2;
    out.conc_ng_ml_cpa = cpa;
    out.conc_ng_dl_t = tt;
    out.capacity = 8;

    CHECK(oyama_pk_simulate(&req, &out) == OYAMA_PK_NO_RESULT);
    CHECK(out.length == 0);
    return 0;
}

static oyama_pk_dose oral_t(double dose_mg, double time_h, oyama_pk_ester ester)
{
    oyama_pk_dose d;
    memset(&d, 0, sizeof d);
    d.id = "oral-t";
    d.route = OYAMA_PK_ROUTE_ORAL;
    d.ester = ester;
    d.time_h = time_h;
    d.dose_mg = dose_mg;
    return d;
}

static int test_oral_t_tu_exposure(void)
{
    const oyama_pk_dose dose = oral_t(40.0, NOW_H - 48.0, OYAMA_PK_ESTER_TU);
    oyama_pk_request req;
    oyama_pk_result out;
    double t[8192], total[8192], e2[8192], cpa[8192], tt[8192];
    double peak = 0.0;
    size_t i;

    memset(&req, 0, sizeof req);
    req.events = &dose;
    req.event_count = 1;
    req.body_weight_kg = 70.0;
    req.now_h = NOW_H;

    memset(&out, 0, sizeof out);
    out.time_h = t;
    out.conc_pg_ml = total;
    out.conc_pg_ml_e2 = e2;
    out.conc_ng_ml_cpa = cpa;
    out.conc_ng_dl_t = tt;
    out.capacity = 8192;

    CHECK(oyama_pk_simulate(&req, &out) == OYAMA_PK_OK);
    for (i = 0; i < out.length; i++) {
        if (out.conc_ng_dl_t[i] > peak) {
            peak = out.conc_ng_dl_t[i];
        }
    }
    CHECK(peak > 0.0);
    CHECK(oyama_pk_interpolate_t(&out, dose.time_h + 4.0) > 0.0);
    CHECK(oyama_pk_interpolate_t(&out, dose.time_h - 1.0) == 0.0);
    return 0;
}

static int test_oral_t_te_is_zero(void)
{
    const oyama_pk_dose dose = oral_t(40.0, NOW_H - 48.0, OYAMA_PK_ESTER_TE);
    oyama_pk_request req;
    oyama_pk_result out;
    double t[8192], total[8192], e2[8192], cpa[8192], tt[8192];
    size_t i;

    memset(&req, 0, sizeof req);
    req.events = &dose;
    req.event_count = 1;
    req.body_weight_kg = 70.0;
    req.now_h = NOW_H;

    memset(&out, 0, sizeof out);
    out.time_h = t;
    out.conc_pg_ml = total;
    out.conc_pg_ml_e2 = e2;
    out.conc_ng_ml_cpa = cpa;
    out.conc_ng_dl_t = tt;
    out.capacity = 8192;

    CHECK(oyama_pk_simulate(&req, &out) == OYAMA_PK_OK);
    for (i = 0; i < out.length; i++) {
        CHECK(out.conc_ng_dl_t[i] == 0.0);
    }
    return 0;
}

static int test_oral_e2_exposure(void)
{
    const double dose_mg = 2.0;
    const double t0 = NOW_H - 200.0;
    const oyama_pk_dose dose = oral_e2(dose_mg, t0);
    oyama_pk_request req;
    oyama_pk_result out;
    double t[8192], total[8192], e2[8192], cpa[8192], tt[8192];
    const double expected_auc =
        (dose_mg * 0.03 / 0.41) * 1e9 / (2.0 * 70.0 * 1000.0);

    memset(&req, 0, sizeof req);
    req.events = &dose;
    req.event_count = 1;
    req.body_weight_kg = 70.0;
    req.now_h = NOW_H;

    memset(&out, 0, sizeof out);
    out.time_h = t;
    out.conc_pg_ml = total;
    out.conc_pg_ml_e2 = e2;
    out.conc_ng_ml_cpa = cpa;
    out.conc_ng_dl_t = tt;
    out.capacity = 8192;

    CHECK(oyama_pk_simulate(&req, &out) == OYAMA_PK_OK);
    CHECK(out.length > 2000);
    CHECK(out.time_h[0] == t0 - 24.0);
    CHECK(out.conc_pg_ml_e2[out.length - 1] < out.conc_pg_ml_e2[out.length / 2]);
    CHECK(out.auc > 0.0);
    CHECK_NEAR(out.auc, expected_auc, 0.002);
    CHECK(oyama_pk_interpolate_e2(&out, t0 + 12.0) > 0.0);
    CHECK(oyama_pk_interpolate_e2(&out, t0 - 1.0) == 0.0);
    return 0;
}

static int test_oral_decays_out_of_window(void)
{
    const oyama_pk_dose dose = oral_e2(2.0, NOW_H - 1000.0);
    oyama_pk_request req;
    oyama_pk_result out;
    double t[8192], total[8192], e2[8192], cpa[8192], tt[8192];
    size_t i;

    memset(&req, 0, sizeof req);
    req.events = &dose;
    req.event_count = 1;
    req.body_weight_kg = 70.0;
    req.now_h = NOW_H;

    memset(&out, 0, sizeof out);
    out.time_h = t;
    out.conc_pg_ml = total;
    out.conc_pg_ml_e2 = e2;
    out.conc_ng_ml_cpa = cpa;
    out.conc_ng_dl_t = tt;
    out.capacity = 8192;

    CHECK(oyama_pk_simulate(&req, &out) == OYAMA_PK_OK);
    /* The engine drops an event once its own decay window is over.  A stale
     * k2_slow from an earlier event must not stretch that window. */
    for (i = 0; i < out.length; i++) {
        if (out.time_h[i] > dose.time_h + 1000.0) {
            CHECK(out.conc_pg_ml_e2[i] == 0.0);
        }
    }
    CHECK(oyama_pk_interpolate_e2(&out, NOW_H) == 0.0);
    return 0;
}

static int test_buffer_too_small(void)
{
    const oyama_pk_dose dose = oral_e2(2.0, NOW_H - 50.0);
    oyama_pk_request req;
    oyama_pk_result out;
    double t[10], total[10], e2[10], cpa[10], tt[10];

    memset(&req, 0, sizeof req);
    req.events = &dose;
    req.event_count = 1;
    req.body_weight_kg = 70.0;
    req.now_h = NOW_H;

    memset(&out, 0, sizeof out);
    out.time_h = t;
    out.conc_pg_ml = total;
    out.conc_pg_ml_e2 = e2;
    out.conc_ng_ml_cpa = cpa;
    out.conc_ng_dl_t = tt;
    out.capacity = 10;

    CHECK(oyama_pk_simulate(&req, &out) == OYAMA_PK_ERR_BUFFER_TOO_SMALL);
    CHECK(out.length > 10);
    return 0;
}

static int test_event_count_limit(void)
{
    const size_t count = (size_t)OYAMA_PK_MAX_EVENTS + 1;
    oyama_pk_dose *events = calloc(count, sizeof *events);
    oyama_pk_request req;
    oyama_pk_result out;
    size_t i;
    int ok;

    if (events == NULL) return 1;
    for (i = 0; i < count; i++) {
        events[i].route = OYAMA_PK_ROUTE_ORAL;
        events[i].ester = OYAMA_PK_ESTER_E2;
        events[i].time_h = NOW_H - (double)(count - i);
        events[i].dose_mg = 1.0;
    }
    memset(&req, 0, sizeof req);
    req.events = events;
    req.event_count = count;
    req.body_weight_kg = 70.0;
    req.now_h = NOW_H;
    memset(&out, 0, sizeof out);
    ok = oyama_pk_simulate(&req, &out) == OYAMA_PK_ERR_TOO_MUCH_DATA &&
         out.length == 0;
    free(events);
    return ok ? 0 : 1;
}

static int test_patch_apply_flood_is_bounded(void)
{
    const size_t count = 20000;
    const pid_t pid = fork();

    if (pid < 0) {
        fprintf(stderr, "FAIL: fork failed\n");
        return 1;
    }
    if (pid == 0) {
        oyama_pk_dose *events;
        oyama_pk_request req;
        oyama_pk_result out;
        oyama_pk_status status;
        size_t i, n;
        double *t, *total, *e2, *cpa, *tt;
        clock_t started;
        double elapsed;

        alarm(60);
        events = calloc(count, sizeof *events);
        if (events == NULL) _exit(2);
        for (i = 0; i < count; i++) {
            events[i].id = "flood";
            events[i].route = OYAMA_PK_ROUTE_PATCH_APPLY;
            events[i].ester = OYAMA_PK_ESTER_E2;
            events[i].time_h = NOW_H - (double)(count - i) * 4.0;
            events[i].dose_mg = 1.0;
        }
        memset(&req, 0, sizeof req);
        req.events = events;
        req.event_count = count;
        req.body_weight_kg = 70.0;
        req.now_h = NOW_H;

        memset(&out, 0, sizeof out);
        oyama_pk_result_init(&out, NULL, NULL, NULL, NULL, NULL, 0);
        status = oyama_pk_simulate(&req, &out);
        if (status != OYAMA_PK_ERR_BUFFER_TOO_SMALL) _exit(3);
        n = out.length;
        if (n == 0) _exit(4);
        t = malloc(n * sizeof *t);
        total = malloc(n * sizeof *total);
        e2 = malloc(n * sizeof *e2);
        cpa = malloc(n * sizeof *cpa);
        tt = malloc(n * sizeof *tt);
        if (!t || !total || !e2 || !cpa || !tt) _exit(5);

        oyama_pk_result_init(&out, t, total, e2, cpa, tt, n);
        started = clock();
        status = oyama_pk_simulate(&req, &out);
        elapsed = (double)(clock() - started) / (double)CLOCKS_PER_SEC;

        if (status != OYAMA_PK_ERR_TOO_MUCH_DATA) _exit(6);
        if (elapsed > 55.0) _exit(7);
        _exit(0);
    }

    {
        int status = 0;
        while (waitpid(pid, &status, 0) < 0) {
            if (errno != EINTR) return 1;
        }
        if (WIFSIGNALED(status)) {
            fprintf(stderr,
                    "FAIL: patch flood probe was killed by signal %d\n",
                    WTERMSIG(status));
            return 1;
        }
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
            fprintf(stderr, "FAIL: patch flood probe failed (exit %d)\n",
                    WIFEXITED(status) ? WEXITSTATUS(status) : -1);
            return 1;
        }
    }
    return 0;
}

static int simulate_one(const oyama_pk_dose *dose, double body_weight_kg,
                        const oyama_pk_params *params, oyama_pk_result *out,
                        double *t, double *total, double *e2, double *cpa,
                        double *tt, size_t capacity)
{
    oyama_pk_request req;

    memset(&req, 0, sizeof req);
    req.events = dose;
    req.event_count = 1;
    req.body_weight_kg = body_weight_kg;
    req.now_h = NOW_H;
    req.params = params;

    memset(out, 0, sizeof *out);
    out->time_h = t;
    out->conc_pg_ml = total;
    out->conc_pg_ml_e2 = e2;
    out->conc_ng_ml_cpa = cpa;
    out->conc_ng_dl_t = tt;
    out->capacity = capacity;
    return oyama_pk_simulate(&req, out);
}

static int test_allocation_failure_is_reported(void)
{
    oyama_pk_dose events[4];
    oyama_pk_request req;
    oyama_pk_result out;
    double t[4096], total[4096], e2[4096], cpa[4096], tt[4096];
    long fail_at;
    int injections = 0;

    memset(events, 0, sizeof events);
    events[0].id = "patch-a";
    events[0].route = OYAMA_PK_ROUTE_PATCH_APPLY;
    events[0].ester = OYAMA_PK_ESTER_E2;
    events[0].time_h = NOW_H - 400.0;
    events[0].dose_mg = 1.0;
    events[0].extras.has_patch_wear_h = 1;
    events[0].extras.patch_wear_h = 168.0;
    events[1].id = "patch-b";
    events[1].route = OYAMA_PK_ROUTE_PATCH_APPLY;
    events[1].ester = OYAMA_PK_ESTER_E2;
    events[1].time_h = NOW_H - 300.0;
    events[1].dose_mg = 1.0;
    events[1].extras.has_patch_wear_h = 1;
    events[1].extras.patch_wear_h = 168.0;
    events[2].id = "remove-a";
    events[2].route = OYAMA_PK_ROUTE_PATCH_REMOVE;
    events[2].ester = OYAMA_PK_ESTER_E2;
    events[2].time_h = NOW_H - 50.0;
    events[3].id = "remove-b";
    events[3].route = OYAMA_PK_ROUTE_PATCH_REMOVE;
    events[3].ester = OYAMA_PK_ESTER_E2;
    events[3].time_h = NOW_H - 20.0;

    memset(&req, 0, sizeof req);
    req.events = events;
    req.event_count = 4;
    req.body_weight_kg = 70.0;
    req.now_h = NOW_H;

    for (fail_at = 0; fail_at < 32; fail_at++) {
        oyama_pk_status status;

        malloc_calls = 0;
        malloc_failed = 0;
        malloc_fail_at = fail_at;
        memset(&out, 0, sizeof out);
        out.time_h = t;
        out.conc_pg_ml = total;
        out.conc_pg_ml_e2 = e2;
        out.conc_ng_ml_cpa = cpa;
        out.conc_ng_dl_t = tt;
        out.capacity = 4096;

        status = oyama_pk_simulate(&req, &out);
        malloc_fail_at = -1;
        if (malloc_failed) {
            injections++;
            CHECK(status == OYAMA_PK_ERR_INTERNAL);
            CHECK(out.length == 0);
        }
    }
    CHECK(injections > 0);
    return 0;
}

static int test_pellet_dose_zero_matches_upstream(void)
{
    oyama_pk_dose dose = oral_e2(0.0, NOW_H - 48.0);
    oyama_pk_request req;
    oyama_pk_result out;
    double t[8192], total[8192], e2[8192], cpa[8192], tt[8192];
    double peak = 0.0;
    size_t i;

    dose.route = OYAMA_PK_ROUTE_PELLET;
    dose.ester = OYAMA_PK_ESTER_T;
    dose.id = "pellet-zero";

    memset(&req, 0, sizeof req);
    req.events = &dose;
    req.event_count = 1;
    req.body_weight_kg = 70.0;
    req.now_h = NOW_H;

    memset(&out, 0, sizeof out);
    out.time_h = t;
    out.conc_pg_ml = total;
    out.conc_pg_ml_e2 = e2;
    out.conc_ng_ml_cpa = cpa;
    out.conc_ng_dl_t = tt;
    out.capacity = 8192;

    CHECK(oyama_pk_simulate(&req, &out) == OYAMA_PK_OK);
    for (i = 0; i < out.length; i++) {
        if (out.conc_ng_dl_t[i] > peak) {
            peak = out.conc_ng_dl_t[i];
        }
    }
    CHECK(peak > 0.0);
    return 0;
}

static int test_pellet_wear_expires(void)
{
    oyama_pk_dose dose = oral_e2(75.0, NOW_H - 5000.0);
    oyama_pk_request req;
    oyama_pk_result out;
    double t[8192], total[8192], e2[8192], cpa[8192], tt[8192];

    dose.route = OYAMA_PK_ROUTE_PELLET;
    dose.ester = OYAMA_PK_ESTER_T;
    dose.id = "pellet-wear";

    memset(&req, 0, sizeof req);
    req.events = &dose;
    req.event_count = 1;
    req.body_weight_kg = 70.0;
    req.now_h = NOW_H;

    memset(&out, 0, sizeof out);
    out.time_h = t;
    out.conc_pg_ml = total;
    out.conc_pg_ml_e2 = e2;
    out.conc_ng_ml_cpa = cpa;
    out.conc_ng_dl_t = tt;
    out.capacity = 8192;

    CHECK(oyama_pk_simulate(&req, &out) == OYAMA_PK_OK);
    CHECK(oyama_pk_interpolate_t(&out, NOW_H) == 0.0);
    return 0;
}

static int test_invalid_inputs_rejected(void)
{
    oyama_pk_dose dose = oral_e2(2.0, NOW_H - 24.0);
    oyama_pk_request req;
    oyama_pk_result out;
    double t[8192], total[8192], e2[8192], cpa[8192], tt[8192];

    CHECK(simulate_one(&dose, 1e-307, NULL, &out, t, total, e2, cpa, tt, 8192)
          == OYAMA_PK_ERR_INVALID_ARGUMENT);
    CHECK(simulate_one(&dose, 1001.0, NULL, &out, t, total, e2, cpa, tt, 8192)
          == OYAMA_PK_ERR_INVALID_ARGUMENT);
    CHECK(simulate_one(&dose, NAN, NULL, &out, t, total, e2, cpa, tt, 8192)
          == OYAMA_PK_ERR_INVALID_ARGUMENT);
    CHECK(simulate_one(&dose, INFINITY, NULL, &out, t, total, e2, cpa, tt, 8192)
          == OYAMA_PK_ERR_INVALID_ARGUMENT);
    CHECK(simulate_one(&dose, 0.0, NULL, &out, t, total, e2, cpa, tt, 8192)
          == OYAMA_PK_NO_RESULT);
    CHECK(simulate_one(&dose, -1.0, NULL, &out, t, total, e2, cpa, tt, 8192)
          == OYAMA_PK_NO_RESULT);
    CHECK(simulate_one(&dose, 20.0, NULL, &out, t, total, e2, cpa, tt, 8192)
          == OYAMA_PK_OK);
    CHECK(simulate_one(&dose, 400.0, NULL, &out, t, total, e2, cpa, tt, 8192)
          == OYAMA_PK_OK);

    dose.dose_mg = -1.0;
    CHECK(simulate_one(&dose, 70.0, NULL, &out, t, total, e2, cpa, tt, 8192)
          == OYAMA_PK_ERR_INVALID_ARGUMENT);
    dose.dose_mg = 10001.0;
    CHECK(simulate_one(&dose, 70.0, NULL, &out, t, total, e2, cpa, tt, 8192)
          == OYAMA_PK_ERR_INVALID_ARGUMENT);
    dose.dose_mg = NAN;
    CHECK(simulate_one(&dose, 70.0, NULL, &out, t, total, e2, cpa, tt, 8192)
          == OYAMA_PK_ERR_INVALID_ARGUMENT);
    dose.dose_mg = INFINITY;
    CHECK(simulate_one(&dose, 70.0, NULL, &out, t, total, e2, cpa, tt, 8192)
          == OYAMA_PK_ERR_INVALID_ARGUMENT);
    dose.dose_mg = 0.0;
    CHECK(simulate_one(&dose, 70.0, NULL, &out, t, total, e2, cpa, tt, 8192)
          == OYAMA_PK_OK);
    dose.dose_mg = 10000.0;
    CHECK(simulate_one(&dose, 70.0, NULL, &out, t, total, e2, cpa, tt, 8192)
          == OYAMA_PK_OK);

    dose = oral_e2(2.0, NOW_H - 24.0);
    memset(&req, 0, sizeof req);
    req.events = &dose;
    req.event_count = 1;
    req.body_weight_kg = 70.0;
    req.now_h = 1e300;
    memset(&out, 0, sizeof out);
    out.time_h = t;
    out.conc_pg_ml = total;
    out.conc_pg_ml_e2 = e2;
    out.conc_ng_ml_cpa = cpa;
    out.conc_ng_dl_t = tt;
    out.capacity = 8192;
    CHECK(oyama_pk_simulate(&req, &out) == OYAMA_PK_ERR_INVALID_ARGUMENT);
    req.now_h = NAN;
    CHECK(oyama_pk_simulate(&req, &out) == OYAMA_PK_ERR_INVALID_ARGUMENT);
    req.now_h = -1.0;
    CHECK(oyama_pk_simulate(&req, &out) == OYAMA_PK_ERR_INVALID_ARGUMENT);
    return 0;
}

static int test_age_ramp(void)
{
    const int birth_year = 1970;
    const double slope_e2 = log(1.0 / 0.75) / (79.0 - 27.0);
    const double slope_t = log(1821.0 / 1390.0) / (67.0 - 27.0);
    const double adult19_e2 = exp(-slope_e2 * (19.0 - 54.0));
    const double adult19_t = exp(-slope_t * (19.0 - 54.0));

    CHECK_NEAR(oyama_pk_age_clearance_multiplier(
                   OYAMA_PK_HORMONE_E2, birth_year, age_time_h(birth_year, 9.0)),
               adult19_e2 * 0.70, 1e-12);
    CHECK_NEAR(oyama_pk_age_clearance_multiplier(
                   OYAMA_PK_HORMONE_E2, birth_year, age_time_h(birth_year, 10.0)),
               adult19_e2 * 0.70, 1e-12);
    CHECK_NEAR(oyama_pk_age_clearance_multiplier(
                   OYAMA_PK_HORMONE_E2, birth_year, age_time_h(birth_year, 11.0)),
               adult19_e2 * 0.74, 1e-12);
    CHECK_NEAR(oyama_pk_age_clearance_multiplier(
                   OYAMA_PK_HORMONE_E2, birth_year, age_time_h(birth_year, 13.5)),
               adult19_e2 * 0.84, 1e-12);
    CHECK_NEAR(oyama_pk_age_clearance_multiplier(
                   OYAMA_PK_HORMONE_E2, birth_year, age_time_h(birth_year, 17.0)),
               adult19_e2 * 0.95, 1e-12);
    CHECK_NEAR(oyama_pk_age_clearance_multiplier(
                   OYAMA_PK_HORMONE_E2, birth_year, age_time_h(birth_year, 19.0)),
               adult19_e2, 1e-12);
    CHECK_NEAR(oyama_pk_age_clearance_multiplier(
                   OYAMA_PK_HORMONE_T, birth_year, age_time_h(birth_year, 9.0)),
               adult19_t * 0.70, 1e-12);
    CHECK_NEAR(oyama_pk_age_clearance_multiplier(
                   OYAMA_PK_HORMONE_E2, birth_year, age_time_h(birth_year, 75.0)),
               exp(-slope_e2 * (75.0 - 54.0)), 1e-12);
    CHECK_NEAR(oyama_pk_age_clearance_multiplier(
                   OYAMA_PK_HORMONE_E2, birth_year, age_time_h(birth_year, 100.0)),
               exp(-slope_e2 * (75.0 - 54.0)), 1e-12);
    return 0;
}

static int test_weight_k3_factor(void)
{
    CHECK_NEAR(oyama_pk_weight_k3_factor(70.0), 1.0, 1e-12);
    CHECK_NEAR(oyama_pk_weight_k3_factor(140.0), pow(2.0, -0.25), 1e-12);
    CHECK_NEAR(oyama_pk_weight_k3_factor(35.0), pow(2.0, 0.25), 1e-12);
    CHECK_NEAR(oyama_pk_weight_k3_factor(0.0), 1.0, 1e-12);
    CHECK_NEAR(oyama_pk_weight_k3_factor(1.0), pow(1.0 / 70.0, -0.25), 1e-12);
    CHECK_NEAR(oyama_pk_weight_k3_factor(-5.0), pow(1.0 / 70.0, -0.25), 1e-12);
    return 0;
}

static int test_weight_scaling_auc(void)
{
    const oyama_pk_dose dose = oral_e2(2.0, NOW_H - 200.0);
    oyama_pk_result light, heavy;
    double lt[8192], ltot[8192], le2[8192], lcpa[8192], ltt[8192];
    double ht[8192], htot[8192], he2[8192], hcpa[8192], htt[8192];

    CHECK(simulate_one(&dose, 70.0, NULL, &light, lt, ltot, le2, lcpa, ltt, 8192) ==
          OYAMA_PK_OK);
    CHECK(simulate_one(&dose, 140.0, NULL, &heavy, ht, htot, he2, hcpa, htt, 8192) ==
          OYAMA_PK_OK);
    CHECK_NEAR(heavy.auc / light.auc, pow(2.0, -0.75), 1e-3);
    return 0;
}

static int test_sublingual_k3_fast(void)
{
    const oyama_pk_dose plain = sublingual_e2(1.0, NOW_H - 12.0, OYAMA_PK_ESTER_E2);
    const oyama_pk_dose ester = sublingual_e2(1.0, NOW_H - 12.0, OYAMA_PK_ESTER_EB);
    oyama_pk_params params;
    oyama_pk_result fast, slow, ester_fast, ester_slow;
    double ft[8192], ftot[8192], fe2[8192], fcpa[8192], ftt[8192];
    double st[8192], stot[8192], se2[8192], scpa[8192], stt[8192];
    double et[8192], etot[8192], ee2[8192], ecpa[8192], ett[8192];
    double qt[8192], qtot[8192], qe2[8192], qcpa[8192], qtt[8192];
    size_t i;

    oyama_pk_params_defaults(&params);
    params.e2_sl_kElimSL = 0.41; /* makes k3_fast == k3 */

    CHECK(simulate_one(&plain, 70.0, NULL, &fast, ft, ftot, fe2, fcpa, ftt, 8192) ==
          OYAMA_PK_OK);
    CHECK(simulate_one(&plain, 70.0, &params, &slow, st, stot, se2, scpa, stt, 8192) ==
          OYAMA_PK_OK);
    CHECK(oyama_pk_interpolate_e2(&fast, plain.time_h + 0.75) <
          oyama_pk_interpolate_e2(&slow, plain.time_h + 0.75));

    CHECK(simulate_one(&ester, 70.0, NULL, &ester_fast, et, etot, ee2, ecpa, ett,
                       8192) == OYAMA_PK_OK);
    CHECK(simulate_one(&ester, 70.0, &params, &ester_slow, qt, qtot, qe2, qcpa, qtt,
                       8192) == OYAMA_PK_OK);
    CHECK(ester_fast.length == ester_slow.length);
    for (i = 0; i < ester_fast.length; i++) {
        CHECK_NEAR(ester_fast.conc_pg_ml_e2[i], ester_slow.conc_pg_ml_e2[i], 1e-12);
    }
    return 0;
}

static int test_peri_event_075(void)
{
    const oyama_pk_dose dose = sublingual_e2(1.0, NOW_H - 1.0, OYAMA_PK_ESTER_E2);
    oyama_pk_result out;
    double t[8192], total[8192], e2[8192], cpa[8192], tt[8192];
    size_t i;
    int found = 0;

    CHECK(simulate_one(&dose, 70.0, NULL, &out, t, total, e2, cpa, tt, 8192) ==
          OYAMA_PK_OK);
    for (i = 0; i < out.length; i++) {
        if (fabs(out.time_h[i] - (dose.time_h + 0.75)) < 1e-9) found = 1;
    }
    CHECK(found);
    return 0;
}

static int test_age_multiplier(void)
{
    const int birth_year = 1970;
    const double at_ref = (birth_year + 0.5 + 54.0 - 1970.0) * HOURS_PER_YEAR;

    CHECK_NEAR(oyama_pk_age_clearance_multiplier(0, birth_year, at_ref), 1.0, 1e-12);
    CHECK_NEAR(oyama_pk_age_clearance_multiplier(1, birth_year, at_ref), 1.0, 1e-12);
    CHECK(oyama_pk_age_clearance_multiplier(0, 0, at_ref) == 1.0);
    CHECK(oyama_pk_age_clearance_multiplier(0, birth_year, at_ref + 20.0 * HOURS_PER_YEAR) < 1.0);
    CHECK(oyama_pk_age_clearance_multiplier(0, birth_year, at_ref - 20.0 * HOURS_PER_YEAR) > 1.0);
    return 0;
}

static int test_api_helpers(void)
{
    oyama_pk_params defaults, sanitized;

    oyama_pk_params_defaults(&defaults);
    CHECK(defaults.e2_kClear == 0.41);
    CHECK(defaults.e2_oral_bio == 0.03);
    CHECK(defaults.t_ff_TE == 0.043);
    CHECK(defaults.t_gel_scrotal == 0.5);

    sanitized = defaults;
    sanitized.e2_kClear = 0.0;
    sanitized.e2_oral_bio = 2.0;
    sanitized.e2_sl_quick = NAN;
    sanitized.t_ff_TC = 0.025;
    oyama_pk_params_sanitize(&sanitized, &sanitized);
    CHECK(sanitized.e2_kClear == 0.001);
    CHECK(sanitized.e2_oral_bio == 1.0);
    CHECK(sanitized.e2_sl_quick == defaults.e2_sl_quick);
    CHECK(sanitized.t_ff_TC == defaults.t_ff_TC);

    oyama_pk_params_sanitize(NULL, &sanitized);
    CHECK(sanitized.e2_kClear == defaults.e2_kClear);

    CHECK(oyama_pk_ester_is_testosterone(OYAMA_PK_ESTER_T));
    CHECK(oyama_pk_ester_is_testosterone(OYAMA_PK_ESTER_TU));
    CHECK(!oyama_pk_ester_is_testosterone(OYAMA_PK_ESTER_CPA));
    CHECK(oyama_pk_ester_is_estradiol(OYAMA_PK_ESTER_EV));
    CHECK(!oyama_pk_ester_is_estradiol(OYAMA_PK_ESTER_TE));
    CHECK(oyama_pk_ester_is_unmodelled(OYAMA_PK_ESTER_SPIRO));
    CHECK(!oyama_pk_ester_is_unmodelled(OYAMA_PK_ESTER_CPA));

    CHECK(oyama_pk_sublingual_theta_from_hold(0.0, NULL) == 0.0);
    CHECK_NEAR(oyama_pk_sublingual_theta_from_hold(2.0, NULL), 0.01, 1e-12);
    CHECK_NEAR(oyama_pk_sublingual_theta_from_hold(15.0, NULL), 0.18, 1e-12);
    CHECK(oyama_pk_sublingual_theta_from_hold(30.0, NULL) > 0.18);

    CHECK(isnan(oyama_pk_interpolate_e2(NULL, 0.0)));
    return 0;
}

int main(void)
{
    if (test_empty_history()) return 1;
    if (test_oral_e2_exposure()) return 1;
    if (test_oral_t_tu_exposure()) return 1;
    if (test_oral_t_te_is_zero()) return 1;
    if (test_invalid_inputs_rejected()) return 1;
    if (test_pellet_dose_zero_matches_upstream()) return 1;
    if (test_pellet_wear_expires()) return 1;
    if (test_allocation_failure_is_reported()) return 1;
    if (test_oral_decays_out_of_window()) return 1;
    if (test_buffer_too_small()) return 1;
    if (test_event_count_limit()) return 1;
    if (test_patch_apply_flood_is_bounded()) return 1;
    if (test_age_ramp()) return 1;
    if (test_weight_k3_factor()) return 1;
    if (test_weight_scaling_auc()) return 1;
    if (test_sublingual_k3_fast()) return 1;
    if (test_peri_event_075()) return 1;
    if (test_age_multiplier()) return 1;
    if (test_api_helpers()) return 1;
    puts("pk_smoke_test: ok");
    return 0;
}
