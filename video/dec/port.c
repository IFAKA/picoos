#include "ih264_typedefs.h"
#include "iv.h"
#include "ivd.h"
#include "ih264d.h"
#include "ih264d_structs.h"
#include "ih264d_function_selector.h"
void ih264d_init_arch(dec_struct_t *c){(void)c;}
void ih264d_init_function_ptr(dec_struct_t *c){ih264d_init_function_ptr_generic(c);}
