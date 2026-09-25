/* This file is part of GDB, the GNU debugger.

   Copyright 2026 Free Software Foundation, Inc.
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

static int
pagefault_func3 (int n)
{
  size_t count = 1e3;
  while (count > 0) count--;

  /* PageFault */
  __global int *src = 0;
  /* Pagefault will be caused by a load instruction, whose result is used
     later on.  Because of this dependency, the thread should be waiting
     for the memory access request to be resolved.  Therefore the pagefault
     will be reported latest at the line where the value would be used.  */
  int num = *src;  /* read-requested */
  n = num;  /* value used */

  return ++n;
}

static int
pagefault_func2 (int n)
{
  return pagefault_func3 (n);
}

static int
pagefault_func1 (int n)
{
  return pagefault_func2 (n);
}

__kernel void
kernel_pagefault (__global int *out)
{
  /* Delay loop */
  volatile int count = 10000;
  while (count > 0)
    count--;

  pagefault_func1 (count);
}
