#ifndef EXT_AGENDA_ACTION_H
#define EXT_AGENDA_ACTION_H
#include "yyjson.h"
int agenda_action(const char *operation, yyjson_val *input, yyjson_mut_doc *doc,
                  yyjson_mut_val *output);
#endif
