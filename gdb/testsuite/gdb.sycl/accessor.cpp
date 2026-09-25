/* This testcase is part of GDB, the GNU debugger.

   Copyright 2019-2026 Free Software Foundation, Inc.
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

#include "../lib/sycl-util.cpp"
#include <sycl/sycl.hpp>

struct user_type
{
  int x;
};

int
main (int argc, char *argv[])
{
  user_type data_in[2][2][2]
    = { { { 1, 2 }, { 3, 4 } }, { { 5, 6 }, { 7, 8 } } };
  user_type data_out[2][2][2];

  int data[3] = { 1, 2, 3 };

  float data_2d[2][2] = { { 1, 2 }, { 3, 4 } };

  sycl::queue queue = { get_sycl_queue (argc, argv) };

  sycl::buffer<int, 1> buffer_1d = { data, sycl::range<1> { 3 } };
  queue.submit ([&] (sycl::handler &cgh)
    {
      auto input = buffer_1d.get_access<sycl::access::mode::read> (cgh);

      cgh.single_task<class simple_kernel_1> ([=] ()
	{
	  int one = input[0];
	  auto id = sycl::id<1> (1);
	  int two = input[id];
	  int dummy = one + two; /* kernel-line-1 */
	});
    }).wait ();

  sycl::buffer<float, 2> buffer_2d = { &data_2d[0][0], sycl::range<2> { 2, 2 } };
  queue.submit ([&] (sycl::handler &cgh)
    {
      auto input = buffer_2d.get_access<sycl::access::mode::read_write> (cgh);

      cgh.single_task<class simple_kernel_2> ([=] ()
	{
	  auto id = sycl::id<2> (1, 1);
	  float value = input[id];
	  float dummy = value; /* kernel-line-2 */
	});
    }).wait ();

  sycl::buffer<user_type, 3> buffer_in
    = { &data_in[0][0][0], sycl::range<3> { 2, 2, 2 } };
  sycl::buffer<user_type, 3> buffer_out
    = { &data_out[0][0][0], sycl::range<3> { 2, 2, 2 } };

  queue.submit ([&] (sycl::handler &cgh)
    {
      auto input = buffer_in.get_access<sycl::access::mode::read> (cgh);
      auto output = buffer_out.get_access<sycl::access::mode::write> (cgh);

      cgh.single_task<class simple_kernel_3> ([=] ()
	{
	  auto id = sycl::id<3> (0, 0, 0);
	  output[id] = input[id];
	  user_type dummy = input[id]; /* kernel-line-3 */
	});
    }).wait ();

  return 0;
}
