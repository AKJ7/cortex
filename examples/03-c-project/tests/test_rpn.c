#include <rpn/rpn.h>

#include <stdio.h>

int main(void) {
    const char *const good[] = {"3", "4", "+", "2", "*"};
    const char *const bad[] = {"1", "+"};
    double result = 0;
    if (!rpn_eval(good, 5, &result) || result != 14) {
        fprintf(stderr, "3 4 + 2 * should be 14\n");
        return 1;
    }
    if (rpn_eval(bad, 2, &result)) {
        fprintf(stderr, "1 + should be invalid\n");
        return 1;
    }
    return 0;
}
