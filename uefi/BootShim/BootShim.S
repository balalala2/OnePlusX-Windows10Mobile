.text
.globl _start
_start:
	b	_Relocate
	.rept 8
	mov	r0, r0
	.endr
	.word	0x016f2818		/* ARM Linux zImage magic at 0x24 */
	.word	0			/* start offset at 0x28 */
	.word	(0x80 + UEFI_SIZE)	/* end offset at 0x2C -> exact start of appended DTB! */

_Relocate:
	adr	r0, _Payload
	ldr	r1, UefiBase
	cmp	r0, r1
	beq	_Entry
	ldr	r2, UefiSize

_CopyLoop:
	ldr	r3, [r0], #4
	str	r3, [r1], #4
	subs	r2, r2, #4
	bgt	_CopyLoop

_Entry:
	ldr	r5, UefiBase
	bx	r5

UefiBase:
	.word UEFI_BASE

UefiSize:
	.word UEFI_SIZE

.ltorg

.org 0x80
_Payload:
