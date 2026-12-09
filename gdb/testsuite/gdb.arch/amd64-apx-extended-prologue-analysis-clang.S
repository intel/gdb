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
   using clang 20.1.2 with flags: -g0 -O1 -S
   -mapx-features=egpr,push2pop2,ppx -mgeneral-regs-only
   -fno-omit-frame-pointer -fno-asynchronous-unwind-tables -fno-addrsig.  */

	.file	"amd64-apx-extended-prologue-analysis.c"
	.text
	.globl	bar                             # -- Begin function bar
	.p2align	4
	.type	bar,@function
bar:                                    # @bar
# %bb.0:
	pushp	%rbp
	movq	%rsp, %rbp
                                        # kill: def $edi killed $edi def $rdi
	leal	(%rdi,%rdi), %eax
	popp	%rbp
	retq
.Lfunc_end0:
	.size	bar, .Lfunc_end0-bar
                                        # -- End function
	.globl	foo                             # -- Begin function foo
	.p2align	4
	.type	foo,@function
foo:                                    # @foo
# %bb.0:
	pushp	%rbp
	movq	%rsp, %rbp
	push2p	%r14, %r15
	push2p	%r12, %r13
	pushp	%rbx
	subq	$264, %rsp                      # imm = 0x108
	movl	%ecx, %r14d
	movl	%edx, %r15d
	movl	%esi, %r12d
	movl	%edi, %ebx
	movl	%edi, %edi
	xorl	%eax, %eax
	.p2align	4
.LBB1_1:                                # =>This Inner Loop Header: Depth=1
	leal	(%rdi,%rax), %ecx
	movb	%cl, -304(%rbp,%rax)
	incq	%rax
	cmpq	$256, %rax                      # imm = 0x100
	jne	.LBB1_1
# %bb.2:
                                        # kill: def $edi killed $edi killed $rdi
	callq	bar
	movl	%eax, %r13d
	movl	%r12d, %edi
	callq	bar
	movl	%eax, %r12d
	movl	%r15d, %edi
	callq	bar
	movl	%eax, %r15d
	movl	%r14d, %edi
	callq	bar
	addl	%ebx, %r13d
	addl	%r12d, %r15d
	addl	%r13d, %r15d
	addl	%r15d, %eax
	addq	$264, %rsp                      # imm = 0x108
	popp	%rbx
	pop2p	%r13, %r12
	pop2p	%r15, %r14
	popp	%rbp
	retq
.Lfunc_end1:
	.size	foo, .Lfunc_end1-foo
                                        # -- End function
	.globl	nocsr                           # -- Begin function nocsr
	.p2align	4
	.type	nocsr,@function
nocsr:                                  # @nocsr
# %bb.0:
	pushp	%rbp
	movq	%rsp, %rbp
	push2p	%r10, %r11
	push2p	%r8, %r9
	push2p	%rdx, %rsi
	pushp	%rcx
	pushq	%rax
	callq	bar
	addq	$8, %rsp
	popp	%rcx
	pop2p	%rsi, %rdx
	pop2p	%r9, %r8
	pop2p	%r11, %r10
	popp	%rbp
	retq
.Lfunc_end2:
	.size	nocsr, .Lfunc_end2-nocsr
                                        # -- End function
	.globl	main                            # -- Begin function main
	.p2align	4
	.type	main,@function
main:                                   # @main
# %bb.0:
	pushp	%rbp
	movq	%rsp, %rbp
	pushp	%rbx
	pushq	%rax
	movl	%edi, %ebx
	leal	1(%rbx), %esi
	leal	2(%rbx), %edx
	leal	(%rbx,%rbx), %ecx
	callq	foo
	movl	%eax, %ecx
	movl	%ebx, %edi
	callq	nocsr
	addl	%ecx, %eax
	movl	%eax, -12(%rbp)
	movl	-12(%rbp), %eax
	addq	$8, %rsp
	popp	%rbx
	popp	%rbp
	retq
.Lfunc_end3:
	.size	main, .Lfunc_end3-main
                                        # -- End function
	.ident	"Ubuntu clang version 20.1.2 (0ubuntu1~24.04.3)"
	.section	".note.GNU-stack","",@progbits
