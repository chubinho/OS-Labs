#include "contracts.h"
#include "integral.h"

float SinIntegral(float A, float B, float e)
{
    return integrate(A, B, e, 1);
}

int GCF(int A, int B)
{
    if (A <= 0 || B <= 0) {
        return 0;
    }

    int limit = A < B ? A : B;
    for (int candidate = limit; candidate > 1; --candidate) {
        if (A % candidate == 0 && B % candidate == 0) {
            return candidate;
        }
    }
    return 1;
}
