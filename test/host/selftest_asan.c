#include <stdlib.h>

int main(void)
{
    volatile char *buf = (volatile char *)malloc(8);
    if (!buf) {
        return 0;
    }
    /* Deliberate heap-buffer-overflow for ASan selftest */
    buf[16] = 42;
    char v = buf[16];
    free((void *)buf);
    return (int)v;
}
