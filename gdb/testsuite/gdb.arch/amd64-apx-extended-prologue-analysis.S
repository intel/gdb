/* This testcase is part of GDB, the GNU debugger.

   Copyright 2025-2026 Free Software Foundation, Inc.
   Copyright (C) 2026 Intel Corporation.

   This program is free software; you can redistribute it and/or modify
   it under the terms of the GNU General Public License as published by
   the Free Software Foundation; either version 3 of the License, or
   (at your option) any later version.

   This program is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
   GNU General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with this program.  If not, see <http://www.gnu.org/licenses/>.  */

/* This file is compiled from gdb.arch/amd64-apx-extended-prologue-analysis.c
   using gcc 14.2.0 with flags: -g0 -O1 -S -mapxf -mgeneral-regs-only
   -fno-omit-frame-pointer.  */

	.file	"amd64-apx-extended-prologue-analysis.c"
	.text
	.globl	bar
	.type	bar, @function
bar:
.LFB0:
	.cfi_startproc
	endbr64
	leal	(%rdi,%rdi), %eax
	ret
	.cfi_endproc
.LFE0:
	.size	bar, .-bar
	.globl	foo
	.type	foo, @function
foo:
.LFB1:
	.cfi_startproc
	endbr64
	pushq	%rbp
	.cfi_def_cfa_offset 16
	.cfi_offset 6, -16
	movq	%rsp, %rbp
	.cfi_def_cfa_register 6
	push2p	%r14, %r15
	push2p	%r12, %r13
	pushp	%rbx
	subq	$280, %rsp
	.cfi_offset 15, -24
	.cfi_offset 14, -32
	.cfi_offset 13, -40
	.cfi_offset 12, -48
	.cfi_offset 3, -56
	movl	%edi, %ebx
	movl	%esi, %r14d
	movl	%edx, %r13d
	movl	%ecx, %r12d
	movq	%fs:40, %rax
	movq	%rax, -56(%rbp)
	xorl	%eax, %eax
	.p2align 5
.L3:
	leal	(%rbx,%rax), %ecx
	movslq	%eax, %rdx
	movb	%cl, -312(%rbp,%rdx)
	addl	$1, %eax
	cmpl	$256, %eax
	jne	.L3
	movl	%ebx, %edi
	call	bar
	movl	%eax, %r15d
	movl	%r14d, %edi
	call	bar
	leal	(%r15,%rax), %r14d
	movl	%r13d, %edi
	call	bar
	addl	%eax, %r14d
	movl	%r12d, %edi
	call	bar
	addl	%r14d, %eax
	addl	%ebx, %eax
	movq	-56(%rbp), %rdx
	subq	%fs:40, %rdx
	jne	.L7
	addq	$280, %rsp
	popp	%rbx
	pop2p	%r13, %r12
	.cfi_remember_state
	.cfi_restore 13
	.cfi_restore 12
	pop2p	%r15, %r14
	.cfi_restore 15
	.cfi_restore 14
	popq	%rbp
	.cfi_def_cfa 7, 8
	ret
.L7:
	.cfi_restore_state
	call	__stack_chk_fail@PLT
	.cfi_endproc
.LFE1:
	.size	foo, .-foo
	.globl	nocsr
	.type	nocsr, @function
nocsr:
.LFB2:
	.cfi_startproc
	endbr64
	pushq	%rbp
	.cfi_def_cfa_offset 16
	.cfi_offset 6, -16
	movq	%rsp, %rbp
	.cfi_def_cfa_register 6
	push2p	%r30, %r31
	push2p	%r28, %r29
	push2p	%r26, %r27
	push2p	%r24, %r25
	push2p	%r22, %r23
	push2p	%r20, %r21
	push2p	%r18, %r19
	push2p	%r16, %r17
	push2p	%r10, %r11
	push2p	%r8, %r9
	push2p	%rsi, %rdi
	push2p	%rdx, %rcx
	.cfi_offset 145, -24
	.cfi_offset 144, -32
	.cfi_offset 143, -40
	.cfi_offset 142, -48
	.cfi_offset 141, -56
	.cfi_offset 140, -64
	.cfi_offset 139, -72
	.cfi_offset 138, -80
	.cfi_offset 137, -88
	.cfi_offset 136, -96
	.cfi_offset 135, -104
	.cfi_offset 134, -112
	.cfi_offset 133, -120
	.cfi_offset 132, -128
	.cfi_offset 131, -136
	.cfi_offset 130, -144
	.cfi_offset 11, -152
	.cfi_offset 10, -160
	.cfi_offset 9, -168
	.cfi_offset 8, -176
	.cfi_offset 5, -184
	.cfi_offset 4, -192
	.cfi_offset 2, -200
	.cfi_offset 1, -208
	call	bar
	pop2p	%rcx, %rdx
	.cfi_restore 2
	.cfi_restore 1
	pop2p	%rdi, %rsi
	.cfi_restore 5
	.cfi_restore 4
	pop2p	%r9, %r8
	.cfi_restore 9
	.cfi_restore 8
	pop2p	%r11, %r10
	.cfi_restore 11
	.cfi_restore 10
	pop2p	%r17, %r16
	.cfi_restore 131
	.cfi_restore 130
	pop2p	%r19, %r18
	.cfi_restore 133
	.cfi_restore 132
	pop2p	%r21, %r20
	.cfi_restore 135
	.cfi_restore 134
	pop2p	%r23, %r22
	.cfi_restore 137
	.cfi_restore 136
	pop2p	%r25, %r24
	.cfi_restore 139
	.cfi_restore 138
	pop2p	%r27, %r26
	.cfi_restore 141
	.cfi_restore 140
	pop2p	%r29, %r28
	.cfi_restore 143
	.cfi_restore 142
	pop2p	%r31, %r30
	.cfi_restore 145
	.cfi_restore 144
	popq	%rbp
	.cfi_def_cfa 7, 8
	ret
	.cfi_endproc
.LFE2:
	.size	nocsr, .-nocsr
	.globl	main
	.type	main, @function
main:
.LFB3:
	.cfi_startproc
	endbr64
	pushq	%rbp
	.cfi_def_cfa_offset 16
	.cfi_offset 6, -16
	movq	%rsp, %rbp
	.cfi_def_cfa_register 6
	push2p	%rbx, %r12
	subq	$16, %rsp
	.cfi_offset 12, -24
	.cfi_offset 3, -32
	movl	%edi, %ebx
	leal	(%rdi,%rdi), %ecx
	leal	2(%rdi), %edx
	leal	1(%rdi), %esi
	call	foo
	movl	%eax, %r12d
	movl	%ebx, %edi
	call	nocsr
	addl	%eax, %r12d
	movl	%r12d, -20(%rbp)
	movl	-20(%rbp), %eax
	addq	$16, %rsp
	pop2p	%r12, %rbx
	.cfi_restore 12
	.cfi_restore 3
	popq	%rbp
	.cfi_def_cfa 7, 8
	ret
	.cfi_endproc
.LFE3:
	.size	main, .-main
	.ident	"GCC: (Ubuntu 14.2.0-4ubuntu2~24.04.1) 14.2.0"
	.section	.note.GNU-stack,"",@progbits
	.section	.note.gnu.property,"a"
	.align 8
	.long	1f - 0f
	.long	4f - 1f
	.long	5
0:
	.string	"GNU"
1:
	.align 8
	.long	0xc0000002
	.long	3f - 2f
2:
	.long	0x3
3:
	.align 8
4:
