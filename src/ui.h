#ifndef XU_UI_H
#define XU_UI_H

#include <stdbool.h>

#include "scan.h"
#include "util.h"

/*
 * Show the interactive checkbox picker.
 * Returns 0 when the user confirms, 1 when cancelled, -1 on error.
 * The returned selection array has list->count entries.
 */
int ui_select(const CandidateList *list, bool **selected_out, XErr *err);

#endif