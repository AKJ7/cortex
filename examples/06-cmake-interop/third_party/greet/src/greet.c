#include "greet.h"

const char *greet_message(void) {
#ifdef GREET_LOUD
    return "HELLO FROM GREET";
#else
    return "hello from greet";
#endif
}
