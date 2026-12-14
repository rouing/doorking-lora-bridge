#include <limits.h>

int main(void)
{
    volatile int x = INT_MAX;
    /* Deliberate signed integer overflow for UBSan selftest */
    int y = x + 1;
    return y == 0 ? 0 : 1;
}
