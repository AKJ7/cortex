#include <rpn/rpn.h>

#include <stdio.h>

int main(int argc, char **argv) {
    double result = 0;
    if (!rpn_eval((const char *const *)(argv + 1), argc - 1, &result)) {
        fprintf(stderr, "usage: rpn 3 4 + 2 '*'\n");
        return 1;
    }
    printf("%g\n", result);
    return 0;
}
