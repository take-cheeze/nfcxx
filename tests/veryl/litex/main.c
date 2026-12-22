#include <irq.h>
#include <libbase/uart.h>

void hellocpp(void);

int main(void) {
#ifdef CONFIG_CPU_HAS_INTERRUPT
    irq_setmask(0);
    irq_setie(1);
#endif
    uart_init();
    hellocpp();
    return 0;
}
