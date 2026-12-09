/* m3b3c.c for any learned game (anyfg.c): the module loader, at the learned flip hook */
#include <stdint.h>
#define ANY_GAME 1
#define M3B3C_LOG any_log_module
#define main m3b3c_main
int m3b3c_main(void);
#include "m3b3c.c"
#undef main
const unsigned int g_threadblob_len = threadblob_blob_len; /* anyfg.c: the code space it takes */
