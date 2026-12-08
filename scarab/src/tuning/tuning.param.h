#ifndef __TUNING_PARAM_H__
#define __TUNING_PARAM_H__

#include "globals/global_types.h"

#define DEF_PARAM(name, variable, type, func, def, const) extern const type variable;
#include "tuning/tuning.param.def"
#undef DEF_PARAM

#endif /* #ifndef __TUNING_PARAM_H__ */
