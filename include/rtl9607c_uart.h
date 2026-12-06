/* SPDX-License-Identifier: GPL-2.0+ */
#ifndef __RTL9607C_UART_H
#define __RTL9607C_UART_H

/* RTL9607C adds 24 input-clock cycles to each divided bit period. */
static inline unsigned int rtl9607c_uart_divisor(unsigned int clock,
					       unsigned int baud)
{
	if (!baud || baud > clock / 40)
		return 0;
	/* Round (clock / baud - 24) / 16 without intermediate overflow. */
	return (clock - 16 * baud) / (16 * baud);
}

#endif
