#ifndef INTEGRAL_H
#define INTEGRAL_H

#include <math.h>

static float integrate(float A, float B, float e, int trapezoids)
{
    if (!isfinite(A) || !isfinite(B) || !isfinite(e) || e <= 0.0f) {
        return NAN;
    }

    double left = fmin(A, B);
    double end = fmax(A, B);
    if (left < end && end - (double)e >= end) {
        return NAN;
    }
    double sum = 0.0;
    double correction = 0.0;
    while (left < end) {
        double right = fmin(left + (double)e, end);
        if (right <= left) {
            return NAN;
        }

        double height = sin(left);
        if (trapezoids) {
            height = (height + sin(right)) / 2.0;
        }
        double contribution = (right - left) * height - correction;
        double updated = sum + contribution;
        correction = (updated - sum) - contribution;
        sum = updated;
        left = right;
    }
    return A > B ? (float)-sum : (float)sum;
}

#endif
