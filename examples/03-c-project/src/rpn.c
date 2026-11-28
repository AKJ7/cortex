#include <rpn/rpn.h>

#include <stdlib.h>
#include <string.h>

enum { kMaxDepth = 64 };

bool rpn_eval(const char *const *tokens, int count, double *result) {
    double stack[kMaxDepth];
    int depth = 0;
    for (int i = 0; i < count; ++i) {
        const char *token = tokens[i];
        if (strlen(token) == 1 && strchr("+-*/", token[0]) != NULL) {
            if (depth < 2) {
                return false;
            }
            const double b = stack[--depth];
            const double a = stack[--depth];
            switch (token[0]) {
            case '+':
                stack[depth++] = a + b;
                break;
            case '-':
                stack[depth++] = a - b;
                break;
            case '*':
                stack[depth++] = a * b;
                break;
            default:
                stack[depth++] = a / b;
                break;
            }
            continue;
        }
        char *end = NULL;
        const double value = strtod(token, &end);
        if (end == token || *end != '\0' || depth == kMaxDepth) {
            return false;
        }
        stack[depth++] = value;
    }
    if (depth != 1) {
        return false;
    }
    *result = stack[0];
    return true;
}
