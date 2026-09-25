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
infinite_loop_func3 (int n)
{
  size_t count = 1e5;
  while (count > 0) count--;
  return ++n;
}

static int
infinite_loop_func2 (int n)
{
  return infinite_loop_func3 (n);
}

static int
infinite_loop_func1 (int n)
{
  return infinite_loop_func2 (n);
}

__kernel void
kernel_infinite_loop (__global int *out)
{
  int acc = 0;
  while (1)
    {
      acc = infinite_loop_func1 (acc);
      if ((acc & 0xFFFFFF) == 0)
	out[0] = acc;
    }
}
