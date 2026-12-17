/* SPDX-License-Identifier: MIT */
/* The linker script's symbols for the interrupt stack. */
#ifndef XINDS_IRQ_H
#define XINDS_IRQ_H

#include <stdint.h>

/* The top of the IRQ stack: the BIOS pushes below it. */
extern uint32_t __sp_irq[];

#endif
