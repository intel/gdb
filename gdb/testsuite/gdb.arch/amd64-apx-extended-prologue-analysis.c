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
int __attribute__ ((noinline))
bar (int x)
{
  return x + x;
}

/* With -mapxf and a frame pointer, this function should generate a
   prologue in shape of:
    push    %rbp
    .cfi_def_cfa_offset 16
    .cfi_offset %rbp, -16
    mov     %rsp, %rbp
    .cfi_def_cfa_register %rbp
    push2p  %reg1, %reg2
    push2p  %reg3, %reg4
    pushp   %reg5
    sub     $XXX, %rsp
    .cfi_offset %reg2, -24
    .cfi_offset %reg1, -32
    .cfi_offset %reg4, -40
    .cfi_offset %reg3, -48
    .cfi_offset %reg5, -56

   push2p pushes its second register first.  Without a frame pointer, a
   single pushp comes first, to align the stack for push2p.  With only
   EGPR enabled, the registers are saved with push, and clang starts the
   frame setup with pushp %rbp.

   So to be able to unwind a register, GDB needs to skip the prologue
   past the register pushes and stack allocation (to access .cfi
   directives).  */
int __attribute__ ((noinline))
foo (int a, int b, int c, int d)
{
  /* "volatile" alone isn't enough for clang to not optimize it out and
     allocate space on the stack.  */
  volatile char s[256];
  for (int i = 0; i < 256; i++)
    s[i] = (char) (a + i);

  a += bar (a) + bar (b) + bar (c) + bar (d);
  return a;
}

/* This function saves all registers that the call to bar may change, the
   extended GPRs %r16 - %r31 included, except %rax, which returns the
   result.  With -mapxf and a frame pointer, it should generate a prologue
   in shape of:
    push    %rbp
    .cfi_def_cfa_offset 16
    .cfi_offset %rbp, -16
    mov     %rsp, %rbp
    .cfi_def_cfa_register %rbp
    push2p  %r30, %r31
    ...
    push2p  %r16, %r17
    push2p  %r10, %r11
    ...
    push2p  %rdx, %rcx
    .cfi_offset %r31, -24
    ...
    .cfi_offset %rdx, -208

   Without a frame pointer, a single pushp comes first, to align the stack
   for push2p.  With only EGPR enabled, the 24 registers are saved with
   single pushes, more than there are legacy GPRs.  clang starts the frame
   setup with pushp %rbp, does not save %r16 - %r31, and pushes %rax only
   to align the stack.  */
__attribute__ ((noinline, no_caller_saved_registers)) int
nocsr (int x)
{
  return bar (x);
}

int
main (int argc, char **argv)
{
  volatile int a = foo (argc, argc + 1, argc + 2, argc * 2) + nocsr (argc);
  return a;
}
