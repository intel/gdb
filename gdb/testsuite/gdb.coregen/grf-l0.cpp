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

#include <level_zero/ze_api.h>
#include <iostream>
#include <vector>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>

#define CHECK_ZE(...) \
    do { \
      ze_result_t r = __VA_ARGS__; \
      if (r != ZE_RESULT_SUCCESS) \
	{ \
	  std::cout << "Level Zero call failed: " << #__VA_ARGS__ \
		    << ", error " << r << std::endl; \
	  std::exit (1); \
	} \
    } while (0)

bool
load_native (const std::string &path, std::vector<uint8_t> &out)
{
  FILE *f = fopen (path.c_str (), "rb");
  if (!f) return false;
  if (fseek (f, 0, SEEK_END))
    {
      fclose (f);
      return false;
    }
  long sz = ftell (f);
  if (sz == -1L)
    {
      fclose (f);
      return false;
    }
  if (fseek (f, 0, SEEK_SET))
    {
      fclose (f);
      return false;
    }

  out.resize (static_cast<size_t> (sz));
  size_t rd = fread (out.data (), 1, out.size (), f);
  fclose (f);
  return rd == out.size ();
}

int
main (int argc, char *argv[])
{
  CHECK_ZE (zeInit (0));

  /* Driver */
  uint32_t driver_count = 0;
  CHECK_ZE (zeDriverGet (&driver_count, nullptr));
  if (driver_count == 0)
    {
      std::cout << "No Level Zero drivers found" << std::endl;
      return 1;
    }
  std::vector<ze_driver_handle_t> drivers (driver_count);
  CHECK_ZE (zeDriverGet (&driver_count, drivers.data ()));
  ze_driver_handle_t driver = drivers[0];

  /* Device */
  uint32_t device_count = 0;
  CHECK_ZE (zeDeviceGet (driver, &device_count, nullptr));
  if (device_count == 0)
    {
      std::cout << "No Level Zero devices found" << std::endl;
      return 1;
    }
  std::vector<ze_device_handle_t> devices (device_count);
  CHECK_ZE (zeDeviceGet (driver, &device_count, devices.data ()));
  ze_device_handle_t device = devices[0];

  /* Context */
  ze_context_handle_t ctx = nullptr;
  ze_context_desc_t ctx_desc = {};
  ctx_desc.stype = ZE_STRUCTURE_TYPE_CONTEXT_DESC;
  CHECK_ZE (zeContextCreate (driver, &ctx_desc, &ctx));

  /* Queues */
  ze_command_queue_desc_t q_desc1 = {};
  q_desc1.stype = ZE_STRUCTURE_TYPE_COMMAND_QUEUE_DESC;
  q_desc1.mode = ZE_COMMAND_QUEUE_MODE_ASYNCHRONOUS;
  q_desc1.priority = ZE_COMMAND_QUEUE_PRIORITY_NORMAL;
  q_desc1.ordinal = 0;
  q_desc1.index = 0;

  ze_command_queue_desc_t q_desc2 = {};
  q_desc2.stype = ZE_STRUCTURE_TYPE_COMMAND_QUEUE_DESC;
  q_desc2.mode = ZE_COMMAND_QUEUE_MODE_ASYNCHRONOUS;
  q_desc2.priority = ZE_COMMAND_QUEUE_PRIORITY_NORMAL;
  q_desc2.ordinal = 0;
  q_desc2.index = 1; /* different CCS */

  ze_command_queue_handle_t q1 = nullptr;
  CHECK_ZE (zeCommandQueueCreate (ctx, device, &q_desc1, &q1));

  ze_command_queue_handle_t q2 = nullptr;
  CHECK_ZE (zeCommandQueueCreate (ctx, device, &q_desc2, &q2));

  /* Lists */
  ze_command_list_desc_t cl_desc1 = {};
  cl_desc1.stype = ZE_STRUCTURE_TYPE_COMMAND_LIST_DESC;
  cl_desc1.commandQueueGroupOrdinal = q_desc1.ordinal;

  ze_command_list_desc_t cl_desc2 = {};
  cl_desc2.stype = ZE_STRUCTURE_TYPE_COMMAND_LIST_DESC;
  cl_desc2.commandQueueGroupOrdinal = q_desc2.ordinal;

  ze_command_list_handle_t cl1 = nullptr;
  CHECK_ZE (zeCommandListCreate (ctx, device, &cl_desc1, &cl1));

  ze_command_list_handle_t cl2 = nullptr;
  CHECK_ZE (zeCommandListCreate (ctx, device, &cl_desc2, &cl2));

  /* Memory */
  ze_device_mem_alloc_desc_t alloc = {};
  alloc.stype = ZE_STRUCTURE_TYPE_DEVICE_MEM_ALLOC_DESC;

  void *bufA = nullptr;
  void *bufB = nullptr;
  CHECK_ZE (zeMemAllocDevice (ctx, &alloc, sizeof (int), 1, device, &bufA));
  CHECK_ZE (zeMemAllocDevice (ctx, &alloc, sizeof (int), 1, device, &bufB));

  std::vector<uint8_t> bin_infinite; /* infinite loop */
  std::vector<uint8_t> bin_pagefault; /* pagefault */

  const char *pf_p = std::getenv ("GRF_L0_PAGEFAULT_BIN");
  const char *il_p = std::getenv ("GRF_L0_INFINITE_BIN");
  if (pf_p == nullptr || il_p == nullptr)
    {
      std::cout << "GRF_L0_PAGEFAULT_BIN or GRF_L0_INFINITE_BIN not set.";
      return 1;
    }
  std::string pf_bin (pf_p);
  std::string il_bin (il_p);
  std::cout << "GRF_L0_PAGEFAULT_BIN : " << pf_bin << std::endl;
  std::cout << "GRF_L0_INFINITE_BIN : " << il_bin << std::endl;

  bool have_infinite = load_native (il_bin, bin_infinite);
  bool have_pagefault = load_native (pf_bin, bin_pagefault);
  if (!have_pagefault || !have_infinite)
    {
      std::cout << "Cannot read bin-files" << std::endl;
      return 1;
    }

  ze_module_handle_t mod1 = nullptr;
  ze_module_handle_t mod2 = nullptr;
  ze_kernel_handle_t k1 = nullptr; /* infinite loop */
  ze_kernel_handle_t k2 = nullptr; /* PF */

  ze_module_desc_t mod_desc1 = {ZE_STRUCTURE_TYPE_MODULE_DESC};
  mod_desc1.format = ZE_MODULE_FORMAT_NATIVE;
  mod_desc1.pInputModule = bin_infinite.data ();
  mod_desc1.inputSize = bin_infinite.size ();
  mod_desc1.pBuildFlags = nullptr;
  CHECK_ZE (zeModuleCreate (ctx, device, &mod_desc1, &mod1, nullptr));
  ze_kernel_desc_t kd1 = {};
  kd1.stype = ZE_STRUCTURE_TYPE_KERNEL_DESC;
  kd1.pKernelName = "kernel_infinite_loop";
  CHECK_ZE (zeKernelCreate (mod1, &kd1, &k1));

  ze_module_desc_t mod_desc2 = {ZE_STRUCTURE_TYPE_MODULE_DESC};
  mod_desc2.format = ZE_MODULE_FORMAT_NATIVE;
  mod_desc2.pInputModule = bin_pagefault.data ();
  mod_desc2.inputSize = bin_pagefault.size ();
  mod_desc2.pBuildFlags = nullptr;
  CHECK_ZE (zeModuleCreate (ctx, device, &mod_desc2, &mod2, nullptr));
  ze_kernel_desc_t kd2 = {};
  kd2.stype = ZE_STRUCTURE_TYPE_KERNEL_DESC;
  kd2.pKernelName = "kernel_pagefault";

  CHECK_ZE (zeKernelCreate (mod2, &kd2, &k2));
  CHECK_ZE (zeKernelSetArgumentValue (k1, 0, sizeof (bufA), &bufA));
  CHECK_ZE (zeKernelSetGroupSize (k1, 1, 1, 1));
  CHECK_ZE (zeKernelSetArgumentValue (k2, 0, sizeof (bufB), &bufB));
  CHECK_ZE (zeKernelSetGroupSize (k2, 1, 1, 1));

  /* Run */
  ze_group_count_t dispatch = {1, 1, 1};
  CHECK_ZE (zeCommandListAppendLaunchKernel (cl1, k1, &dispatch, nullptr, 0,
					    nullptr));
  CHECK_ZE (zeCommandListAppendLaunchKernel (cl2, k2, &dispatch, nullptr, 0,
					    nullptr));

  CHECK_ZE (zeCommandListClose (cl1));
  CHECK_ZE (zeCommandListClose (cl2));

  CHECK_ZE (zeCommandQueueExecuteCommandLists (q1, 1, &cl1, nullptr));
  CHECK_ZE (zeCommandQueueExecuteCommandLists (q2, 1, &cl2, nullptr));

  std::cout << "Pre-sync\n";
  CHECK_ZE (zeCommandQueueSynchronize (q1, UINT64_MAX));
  CHECK_ZE (zeCommandQueueSynchronize (q2, UINT64_MAX));
  std::cout << "Done\n";

  /* Cleanup */
  CHECK_ZE (zeKernelDestroy (k1));
  CHECK_ZE (zeKernelDestroy (k2));
  CHECK_ZE (zeModuleDestroy (mod1));
  CHECK_ZE (zeModuleDestroy (mod2));
  CHECK_ZE (zeMemFree (ctx, bufA));
  CHECK_ZE (zeMemFree (ctx, bufB));
  CHECK_ZE (zeCommandListDestroy (cl1));
  CHECK_ZE (zeCommandListDestroy (cl2));
  CHECK_ZE (zeCommandQueueDestroy (q1));
  CHECK_ZE (zeCommandQueueDestroy (q2));
  CHECK_ZE (zeContextDestroy (ctx));

  return 0;
}
