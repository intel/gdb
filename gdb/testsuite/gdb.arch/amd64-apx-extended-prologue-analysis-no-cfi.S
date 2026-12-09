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
   -fno-omit-frame-pointer -fno-asynchronous-unwind-tables.  */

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
	pushq	%rbp
	movq	%rsp, %rbp
	push2p	%r14, %r15
	push2p	%r12, %r13
	pushp	%rbx
	subq	$280, %rsp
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
	pop2p	%r15, %r14
	popq	%rbp
	ret
.L7:
	call	__stack_chk_fail@PLT
	.size	foo, .-foo
	.globl	nocsr
	.type	nocsr, @function
nocsr:
	endbr64
	pushq	%rbp
	movq	%rsp, %rbp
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
	call	bar
	pop2p	%rcx, %rdx
	pop2p	%rdi, %rsi
	pop2p	%r9, %r8
	pop2p	%r11, %r10
	pop2p	%r17, %r16
	pop2p	%r19, %r18
	pop2p	%r21, %r20
	pop2p	%r23, %r22
	pop2p	%r25, %r24
	pop2p	%r27, %r26
	pop2p	%r29, %r28
	pop2p	%r31, %r30
	popq	%rbp
	ret
	.size	nocsr, .-nocsr
	.globl	main
	.type	main, @function
main:
	endbr64
	pushq	%rbp
	movq	%rsp, %rbp
	push2p	%rbx, %r12
	subq	$16, %rsp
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
	popq	%rbp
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
