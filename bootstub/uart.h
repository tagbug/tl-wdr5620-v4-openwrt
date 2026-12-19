#ifndef WDR5620_UART_H
#define WDR5620_UART_H

#include <stdint.h>

/*
 * MT7620A UART0 (UARTLITE) KSEG1 registers verified against U-Boot 1.1.3
 * disassembly (0x8020c776..0x8020c7d0 in uboot_mips16.asm).
 * U-Boot initializes baudrate=57600 8N1 (LCR=0x03, DLL=43) before jumping.
 */
#define MT7620_UART0_RBR	(*(volatile uint32_t *)0xB0000C00u)
#define MT7620_UART0_THR	(*(volatile uint32_t *)0xB0000C04u)
#define MT7620_UART0_LSR	(*(volatile uint32_t *)0xB0000C1Cu)
#define UART_LSR_THRE_TEMT	0x40u

static inline void uart_putc_raw(char c)
{
	while ((MT7620_UART0_LSR & UART_LSR_THRE_TEMT) == 0u)
		;
	MT7620_UART0_THR = (uint8_t)c;
}

static inline void uart_putc(char c)
{
	if (c == '\n')
		uart_putc_raw('\r');
	uart_putc_raw(c);
}

static inline void uart_puts(const char *s)
{
	while (*s)
		uart_putc(*s++);
}

static inline void uart_puthex32(uint32_t v)
{
	static const char hex[] = "0123456789abcdef";
	int i;
	for (i = 28; i >= 0; i -= 4)
		uart_putc(hex[(v >> i) & 0xfu]);
}

#endif
