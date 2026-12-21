/* one core runs the whole decoder, so no threads or locks are needed */
#include "ih264_typedefs.h"
#include "ithread.h"
UWORD32 ithread_get_handle_size(void){return 4;}
UWORD32 ithread_get_mutex_lock_size(void){return 4;}
WORD32 ithread_get_cond_struct_size(void){return 4;}
WORD32 ithread_create(void *h,void *a,void *f,void *b){return 0;}
void ithread_exit(void *v){}
WORD32 ithread_join(void *h,void **r){return 0;}
WORD32 ithread_mutex_init(void *m){return 0;}
WORD32 ithread_mutex_destroy(void *m){return 0;}
WORD32 ithread_mutex_lock(void *m){return 0;}
WORD32 ithread_mutex_unlock(void *m){return 0;}
void ithread_yield(void){}
WORD32 ithread_cond_init(void *c){return 0;}
WORD32 ithread_cond_destroy(void *c){return 0;}
WORD32 ithread_cond_wait(void *c,void *m){return 0;}
WORD32 ithread_cond_signal(void *c){return 0;}
WORD32 ithread_set_affinity(WORD32 c){return 0;}
void ithread_set_name(CHAR *n){}
