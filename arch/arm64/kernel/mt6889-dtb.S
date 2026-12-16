/*
 * The board device tree, linked into the kernel image itself.
 *
 * LK applies the dtbo partition on top of the base tree carried by the boot
 * image and only accepts the stock tree, so the boot image keeps the stock
 * DTB and setup_arch() swaps in this one.
 */
	.section .rodata, "a"
	.balign 8
	.global _binary_mt6889_board_dtb_start
	.global _binary_mt6889_board_dtb_end
_binary_mt6889_board_dtb_start:
	.incbin "arch/arm64/kernel/mt6889-board.dtb"
_binary_mt6889_board_dtb_end:
