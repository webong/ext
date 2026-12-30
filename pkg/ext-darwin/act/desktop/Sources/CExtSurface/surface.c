/* lib/surface, compiled into this package from its own sources as one file, which keeps the pinned
 * parser's names out of the program that links it. */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#define yyjson_api static
#include "../../../../../../util/yyjson/yyjson.c"
#pragma clang diagnostic pop
#include "../../../../../../lib/surface/src/rules.c"
#include "../../../../../../lib/surface/src/desktops.c"
