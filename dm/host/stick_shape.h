#pragma once
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

// Stick shape for controllers: DM_PAD_STICK_DZ=<0..0.5> is a radial dead zone (a stick resting a little off centre stays at rest), DM_PAD_STICK_SENS=<0.25..3> scales the
// deflection past it (above 1 a smaller tilt reaches full). The length past the dead zone is rescaled to start at 0 and clamped to the unit circle, so the direction is kept.
// Both unset (0 and 1): the axes go to the game as GameController gives them, each on its own, as before
#define IM_DZ_MAX 0.5
#define IM_SENS_MIN 0.25
#define IM_SENS_MAX 3.0
typedef struct { float dz, sens; } stick_shape;
static void stick_shape_default(stick_shape *s) { s->dz = 0; s->sens = 1; }
static int stick_shape_is_default(const stick_shape *s) { return s->dz == 0 && s->sens == 1; }
// 1 when v is a plain decimal number in [lo, hi] (no sign or space before it, no hex, nothing after it), as the launcher's other range checks; *out gets it
static int im_number(const char *v, double lo, double hi, double *out) {
    if (!v || !*v || strpbrk(v, "xX") || !(*v == '.' || (*v >= '0' && *v <= '9'))) return 0;
    char *end; double x = strtod(v, &end);
    if (*end || x != x || x < lo || x > hi) return 0;
    if (out) *out = x;
    return 1;
}
// Reads DM_PAD_STICK_DZ / DM_PAD_STICK_SENS values (NULL: unset); returns the number of values left out as malformed or out of range
static int stick_shape_parse(stick_shape *s, const char *dz, const char *sens) {
    int bad = 0; double x;
    if (dz && *dz) { if (im_number(dz, 0, IM_DZ_MAX, &x)) s->dz = (float)x; else bad++; }
    if (sens && *sens) { if (im_number(sens, IM_SENS_MIN, IM_SENS_MAX, &x)) s->sens = (float)x; else bad++; }
    return bad;
}
static void stick_shape_apply(const stick_shape *s, float *x, float *y) {
    if (stick_shape_is_default(s)) return;
    float r = sqrtf(*x * *x + *y * *y);
    if (r <= s->dz) { *x = *y = 0; return; }
    float n = (r - s->dz) / (1 - s->dz) * s->sens;
    if (n > 1) n = 1;
    *x = *x / r * n; *y = *y / r * n;
}

static void stick_shape_axes(const stick_shape *s, int32_t axes[4]) {
    if (stick_shape_is_default(s)) return;
    for (int i = 0; i < 4; i += 2) {
        float x = axes[i] / 32767.0f, y = axes[i + 1] / 32767.0f;
        stick_shape_apply(s, &x, &y);
        axes[i] = (int32_t)lrintf(x * 32767.0f);
        axes[i + 1] = (int32_t)lrintf(y * 32767.0f);
    }
}
