#include "contracts.h"
#include "integral.h"

float SinIntegral(float A, float B, float e)
{
    return integrate(A, B, e, 0);
}

int GCF(int A, int B)
{
    if (A <= 0 || B <= 0) {
        return 0;
    }
    while (B != 0) {
        int remainder = A % B;
        A = B;
        B = remainder;
    }
    return A;
}
