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
   using gcc 14.2.0 with flags: -g0 -O1 -S -mapx-features=egpr
   -mgeneral-regs-only -fno-omit-frame-pointer
   -fno-asynchronous-unwind-tables.  */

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
	pushq	%r15
	pushq	%r14
	pushq	%r13
	pushq	%r12
	pushq	%rbx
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
	popq	%rbx
	popq	%r12
	popq	%r13
	popq	%r14
	popq	%r15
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
	pushq	%r31
	pushq	%r30
	pushq	%r29
	pushq	%r28
	pushq	%r27
	pushq	%r26
	pushq	%r25
	pushq	%r24
	pushq	%r23
	pushq	%r22
	pushq	%r21
	pushq	%r20
	pushq	%r19
	pushq	%r18
	pushq	%r17
	pushq	%r16
	pushq	%r11
	pushq	%r10
	pushq	%r9
	pushq	%r8
	pushq	%rdi
	pushq	%rsi
	pushq	%rcx
	pushq	%rdx
	call	bar
	popq	%rdx
	popq	%rcx
	popq	%rsi
	popq	%rdi
	popq	%r8
	popq	%r9
	popq	%r10
	popq	%r11
	popq	%r16
	popq	%r17
	popq	%r18
	popq	%r19
	popq	%r20
	popq	%r21
	popq	%r22
	popq	%r23
	popq	%r24
	popq	%r25
	popq	%r26
	popq	%r27
	popq	%r28
	popq	%r29
	popq	%r30
	popq	%r31
	popq	%rbp
	ret
	.size	nocsr, .-nocsr
	.globl	main
	.type	main, @function
main:
	endbr64
	pushq	%rbp
	movq	%rsp, %rbp
	pushq	%r12
	pushq	%rbx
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
	popq	%rbx
	popq	%r12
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
