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
   -fomit-frame-pointer -fno-asynchronous-unwind-tables.  */

	.file	"amd64-apx-extended-prologue-analysis.c"
	.text
	.globl	bar
	.type	bar, @function
bar:
	endbr64
	leal	(%rdi,%rdi), %eax
	ret
	.size	bar, .-bar
	.globl	foo
	.type	foo, @function
foo:
	endbr64
	pushp	%r14
	push2p	%r12, %r13
	push2p	%rbx, %rbp
	subq	$272, %rsp
	movl	%edi, %ebx
	movl	%esi, %r13d
	movl	%edx, %r12d
	movl	%ecx, %ebp
	movq	%fs:40, %rax
	movq	%rax, 264(%rsp)
	xorl	%eax, %eax
	.p2align 5
.L3:
	leal	(%rbx,%rax), %ecx
	movslq	%eax, %rdx
	movb	%cl, 8(%rsp,%rdx)
	addl	$1, %eax
	cmpl	$256, %eax
	jne	.L3
	movl	%ebx, %edi
	call	bar
	movl	%eax, %r14d
	movl	%r13d, %edi
	call	bar
	leal	(%r14,%rax), %r13d
	movl	%r12d, %edi
	call	bar
	addl	%eax, %r13d
	movl	%ebp, %edi
	call	bar
	addl	%r13d, %eax
	addl	%ebx, %eax
	movq	264(%rsp), %rdx
	subq	%fs:40, %rdx
	jne	.L7
	addq	$272, %rsp
	pop2p	%rbp, %rbx
	pop2p	%r13, %r12
	popp	%r14
	ret
.L7:
	call	__stack_chk_fail@PLT
	.size	foo, .-foo
	.globl	nocsr
	.type	nocsr, @function
nocsr:
	endbr64
	pushp	%r31
	push2p	%r29, %r30
	push2p	%r27, %r28
	push2p	%r25, %r26
	push2p	%r23, %r24
	push2p	%r21, %r22
	push2p	%r19, %r20
	push2p	%r17, %r18
	push2p	%r11, %r16
	push2p	%r9, %r10
	push2p	%rdi, %r8
	push2p	%rcx, %rsi
	pushp	%rdx
	subq	$8, %rsp
	call	bar
	addq	$8, %rsp
	popp	%rdx
	pop2p	%rsi, %rcx
	pop2p	%r8, %rdi
	pop2p	%r10, %r9
	pop2p	%r16, %r11
	pop2p	%r18, %r17
	pop2p	%r20, %r19
	pop2p	%r22, %r21
	pop2p	%r24, %r23
	pop2p	%r26, %r25
	pop2p	%r28, %r27
	pop2p	%r30, %r29
	popp	%r31
	ret
	.size	nocsr, .-nocsr
	.globl	main
	.type	main, @function
main:
	endbr64
	pushp	%rbp
	pushp	%rbx
	subq	$24, %rsp
	movl	%edi, %ebx
	leal	(%rdi,%rdi), %ecx
	leal	2(%rdi), %edx
	leal	1(%rdi), %esi
	call	foo
	movl	%eax, %ebp
	movl	%ebx, %edi
	call	nocsr
	addl	%eax, %ebp
	movl	%ebp, 12(%rsp)
	movl	12(%rsp), %eax
	addq	$24, %rsp
	popp	%rbx
	popp	%rbp
	ret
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
