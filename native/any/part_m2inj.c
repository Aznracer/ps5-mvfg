/* m2inj.c for any learned game (anyfg.c) */
#include <stdint.h>
#define ANY_GAME 1
#define M2INJ_LOG any_log_line
#define main m2inj_main
int m2inj_main(void);
#include "m2inj.c"
#undef main
