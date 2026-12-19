ENTRY(_start)

SECTIONS
{
	. = 0x80008000;

	.text.entry : AT(0x80008000) {
		_entry_start = .;
		*(.text.entry)
		. = ALIGN(16);
		_entry_end = .;
	}

	_payload_lma = LOADADDR(.text.entry) + SIZEOF(.text.entry);

	.reloc 0x83800000 : AT(_payload_lma) {
		_payload_vma = .;
		*(.text .text.*)
		*(.rodata .rodata.* .srodata .srodata.*)
		*(.data .data.* .sdata .sdata.*)
		*(.got .got.*)
		. = ALIGN(16);
		_payload_end_vma = .;
	}

	_uimage_lma = _payload_lma + (_payload_end_vma - _payload_vma);

	.bss (NOLOAD) : {
		. = ALIGN(16);
		__bss_start = .;
		*(.bss .bss.* .sbss .sbss.* COMMON)
		. = ALIGN(32);
		__bss_end = .;
	}

	/DISCARD/ : {
		*(.reginfo)
		*(.MIPS.abiflags)
		*(.pdr)
		*(.mdebug*)
		*(.comment)
		*(.note*)
		*(.eh_frame*)
	}
}
