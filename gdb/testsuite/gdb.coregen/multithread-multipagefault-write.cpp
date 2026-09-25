/* This testcase is part of GDB, the GNU debugger.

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

#include <sycl/sycl.hpp>
#include "../lib/sycl-util.cpp"

/* number of threads = DATA_SIZE / SUB_GROUP_SIZE.
   XE_HPG has a smaller sub-group size, but this test
   is not intended for that platform.  */
#define DATA_SIZE 512
#define SUB_GROUP_SIZE 16

/* Number of threads to hit the pagefault.  */
#ifndef PF_THREADS
#define PF_THREADS 1
#endif

int
pf (int myWid, int sub_group_size)
{
  int *nullptr_ptr = nullptr;
  *nullptr_ptr = 123;  /* pf-line */

  return sub_group_size + myWid;
}

int
fourth (int myWid)
{
  int result;

  /* In this function, some threads will call function 'pf' in
     which they fail with a pagefault.  Number of failing threads
     is defined by macro PF_THREADS.  */

  if (myWid < (SUB_GROUP_SIZE * PF_THREADS))
    {
      /* Spin a while before entering 'pf', to
	 let other threads enter this function.  */
      size_t count = 1e3;
      while (count > 0) count--;

      result = pf (myWid, SUB_GROUP_SIZE);  /* func-fourth */
    }
  else
    {
      /* Spin a while, to keep non-faulting threads alive.  */
      size_t count = 1e4;
      while (count > 0) count--;

      result = myWid;
    }
  return result;
}

int
third (int myWid)
{
  return fourth (myWid);  /* func-third */
}

int
second (int myWid)
{
  return third (myWid);  /* func-second */
}

int
first (int myWid)
{
  int result = second (myWid);  /* func-first */
  return result;
}

static void
kernel (int argc, char *argv[], int *out)
{
  { /* Extra scope enforces waiting on the kernel.  */
    sycl::queue deviceQueue {get_sycl_queue (argc, argv)};
    sycl::range<1> dataRange {DATA_SIZE};
    sycl::buffer<int, 1> bufferOut {&out[0], dataRange};

    deviceQueue.submit ([&] (sycl::handler& cgh)
      {
	auto accessorOut
	  = bufferOut.get_access<sycl::access::mode::write> (cgh);

	cgh.parallel_for (dataRange, [=] (sycl::id<1> wiID)
			  [[sycl::reqd_sub_group_size (SUB_GROUP_SIZE)]]
	  {
	    accessorOut[wiID] = first (wiID); /* kernel-line */
	  });
      });
  }
}

int
main (int argc, char *argv[])
{
  int out[DATA_SIZE];

  std::cout << "Will trigger pagefault on " << PF_THREADS << " thread(s)."
    << std::endl;

  kernel (argc, argv, out);

  return 0;
}
