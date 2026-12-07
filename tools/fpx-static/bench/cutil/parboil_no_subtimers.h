/* Force-included into Parboil's histo: its sub-timers crash in Parboil's timer library
 * (pb_SwitchToSubTimer / cudaEventElapsedTime on current CUDA and gcc). They only split the
 * kernel time in histo's printout, so they are folded into their parent timer. */
#include <parboil.h>
#define pb_AddSubTimer(timers, label, category) ((void)0)
#define pb_SwitchToSubTimer(timers, label, category) pb_SwitchToTimer((timers), (category))
