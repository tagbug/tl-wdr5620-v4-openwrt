/*
 * Shared MIPS32r2 LE entry and self-relocation stub for TL-WDR5620 v4.
 * Linked at 0x80008000 (.text.entry); relocates payload to 0x83800000.
 */
	.section .text.entry, "ax", @progbits
	.set noreorder
	.globl _start
	.type _start, @function
_start:
	di
	ehb
	mfc0	$t0, $12		/* CP0_STATUS */
	ori	$t0, $t0, 0x1f		/* clear ERL, EXL, IE, KSU */
	xori	$t0, $t0, 0x1f
	mtc0	$t0, $12
	ehb

	/* Copy .reloc from _payload_lma (0x80008xxx) to _payload_vma (0x83800000) */
	la	$t0, _payload_lma
	la	$t1, _payload_vma
	la	$t2, _payload_end_vma
	beq	$t1, $t2, 2f
	nop
1:
	lw	$t3, 0($t0)
	sw	$t3, 0($t1)
	addiu	$t0, $t0, 4
	addiu	$t1, $t1, 4
	bne	$t1, $t2, 1b
	nop
2:
	/* Zero .bss [__bss_start, __bss_end) */
	la	$t0, __bss_start
	la	$t1, __bss_end
	beq	$t0, $t1, 4f
	nop
3:
	sw	$zero, 0($t0)
	addiu	$t0, $t0, 4
	bne	$t0, $t1, 3b
	nop
4:
	/* Flush D-cache & invalidate I-cache for [_payload_vma, __bss_end) */
	la	$t0, _payload_vma
	la	$t1, __bss_end
	beq	$t0, $t1, 6f
	nop
5:
	cache	0x15, 0($t0)		/* Hit_Writeback_Inv_D */
	sync
	cache	0x10, 0($t0)		/* Hit_Invalidate_I */
	addiu	$t0, $t0, 32
	bne	$t0, $t1, 5b
	nop
6:
	sync
	ehb

	/* Initialize high-RAM stack at 0x83FF0000 and jump to relocated stub_main */
	lui	$sp, 0x83FF
	move	$gp, $zero
	la	$a0, _uimage_lma
	la	$t9, stub_main
	jalr	$t9
	nop

halt_loop:
	b	halt_loop
	nop
	.size _start, . - _start

	.section .text, "ax", @progbits
	.globl flush_icache_dcache
	.type flush_icache_dcache, @function
/* void flush_icache_dcache(uint32_t start, uint32_t len) */
flush_icache_dcache:
	beqz	$a1, 2f
	nop
	addu	$t1, $a0, $a1
	addiu	$t1, $t1, -1
	li	$t2, -32
	and	$t0, $a0, $t2
	and	$t1, $t1, $t2
1:
	cache	0x15, 0($t0)		/* Hit_Writeback_Inv_D */
	sync
	cache	0x10, 0($t0)		/* Hit_Invalidate_I */
	bne	$t0, $t1, 1b
	addiu	$t0, $t0, 32
	sync
	ehb
2:
	jr	$ra
	nop
	.size flush_icache_dcache, . - flush_icache_dcache

	.globl flush_dcache_range
	.type flush_dcache_range, @function
/* void flush_dcache_range(uint32_t start, uint32_t len) */
flush_dcache_range:
	beqz	$a1, 2f
	nop
	addu	$t1, $a0, $a1
	addiu	$t1, $t1, -1
	li	$t2, -32
	and	$t0, $a0, $t2
	and	$t1, $t1, $t2
1:
	cache	0x15, 0($t0)		/* Hit_Writeback_Inv_D */
	bne	$t0, $t1, 1b
	addiu	$t0, $t0, 32
	sync
	ehb
2:
	jr	$ra
	nop
	.size flush_dcache_range, . - flush_dcache_range
