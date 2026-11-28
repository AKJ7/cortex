#ifndef RPN_RPN_H
#define RPN_RPN_H

#include <stdbool.h>

/* Evaluates a reverse Polish expression of `count` tokens ("3", "4", "+").
 * Returns false for an invalid expression. */
bool rpn_eval(const char *const *tokens, int count, double *result);

#endif
