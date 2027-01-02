#pragma once
#include <xc/cdefs.h>

__XC_BEGIN_DECLS
int remove(const char *path);
int rename(const char *old_path, const char *new_path);
__XC_END_DECLS
