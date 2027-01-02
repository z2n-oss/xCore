#include <limits.h>
#include <setjmp.h>

static int nested(jmp_buf parent) {
    jmp_buf here;
    volatile int phase = 0;
    switch (setjmp(here)) {
    case 0:
        phase = 1;
        longjmp(here, 0);
    case 1:
        if (phase != 1)
            return 1;
        phase = 2;
        longjmp(here, INT_MAX);
    case INT_MAX:
        if (phase != 2)
            return 2;
        longjmp(parent, INT_MIN);
    default:
        return 3;
    }
}

int main(void) {
    jmp_buf outer;
    volatile int marker = 0;
    switch (setjmp(outer)) {
    case 0:
        marker = 1;
        return nested(outer);
    case INT_MIN:
        return marker == 1 ? 49 : 4;
    default:
        return 5;
    }
}
