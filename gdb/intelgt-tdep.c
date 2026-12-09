/* Target-dependent code for the Intel(R) Graphics Technology architecture.

   Copyright (C) 2019-2026 Free Software Foundation, Inc.
   Copyright (C) 2019-2026 Intel Corporation.

   This file is part of GDB.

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

#include "defs.h"
#include "arch-utils.h"
#include "arch/intelgt.h"
#include "dwarf2/frame.h"
#include "extract-store-integer.h"
#include "frame-unwind.h"
#include "cli/cli-cmds.h"
#include "gdbsupport/common-gdbthread.h"
#include "gdbsupport/gdb_obstack.h"
#include "gdbtypes.h"
#include "reggroups.h"
#include "target.h"
#include "target-descriptions.h"
#include "value.h"
#include "disasm.h"
#if defined (HAVE_LIBIGA64)
#include "iga/iga.h"
#endif /* defined (HAVE_LIBIGA64)  */
#include "gdbthread.h"
#include "inferior.h"
#include "user-regs.h"
#include "objfiles.h"
#include "observable.h"
#include "block.h"
#include "elf-bfd.h"
#include "infcall.h"
#include "exceptions.h"
#include "gdbcore.h"
#include "elfnote-file.h"
#include "regset.h"
#include "solib.h"
#include "symfile.h"
#include "xml-tdesc.h"
#include "gdbsupport/selftest.h"
#include <algorithm>
#include <array>
#include <optional>
#include <unordered_map>
#include <sstream>
#if defined (HAVE_LIBYAML_CPP)
#include <yaml-cpp/yaml.h>
#include "gdb_bfd.h"
#endif


/* The maximum number of GRF registers to be used when passing function
   arguments.  */
constexpr int INTELGT_MAX_GRF_REGS_FOR_ARGS = 12;

/* The maximum number of GRF registers to be used for the return value.  */
constexpr int INTELGT_MAX_GRF_REGS_FOR_RET = 8;

/* The maximum size in bytes of a promotable struct.  */
constexpr int PROMOTABLE_STRUCT_MAX_SIZE = 16;

/* Intelgt FE stack alignment size in bytes.  */
constexpr int OWORD_SIZE = 16;

/* Global debug flag.  */
static bool intelgt_debug = false;

#define dprintf(...)						\
  do								\
    {								\
      if (intelgt_debug)					\
	{							\
	  gdb_printf (gdb_stdlog, "%s: ", __func__);		\
	  gdb_printf (gdb_stdlog, __VA_ARGS__);			\
	  gdb_printf (gdb_stdlog, "\n");			\
	}							\
    }								\
  while (0)

/* Regnum pair describing the assigned regnum range for a single
   regset.  */

struct regnum_range
{
  int start;
  int end;
};

/* Header common to all implicit arguments structure versions.
   Used to determine the version and size before parsing.  */
struct implicit_args_header
{
  uint8_t struct_size;
  uint8_t struct_version;
};

/* Implicit arguments structure, version 0.
   The lifespan of a structure and the corresponding local ID table is
   the corresponding kernel dispatch.  */
struct implicit_args_v0
{
  implicit_args_header header;
  uint8_t num_work_dim;
  uint8_t simd_width;
  uint32_t local_size_x;
  uint32_t local_size_y;
  uint32_t local_size_z;
  uint64_t global_size_x;
  uint64_t global_size_y;
  uint64_t global_size_z;
  uint64_t printf_buffer_ptr;
  uint64_t global_offset_x;
  uint64_t global_offset_y;
  uint64_t global_offset_z;
  uint64_t local_id_table_ptr;
  uint32_t group_count_x;
  uint32_t group_count_y;
  uint32_t group_count_z;
  uint64_t rt_global_buffer_ptr;
  uint64_t assert_buffer_ptr;
};

/* Implicit arguments structure, version 1.  Identical with version 0 up
   to assert_buffer_ptr.  */
struct implicit_args_v1 {
  implicit_args_header header;
  uint8_t num_work_dim;
  uint8_t simd_width;
  uint32_t local_size_x;
  uint32_t local_size_y;
  uint32_t local_size_z;
  uint64_t global_size_x;
  uint64_t global_size_y;
  uint64_t global_size_z;
  uint64_t printf_buffer_ptr;
  uint64_t global_offset_x;
  uint64_t global_offset_y;
  uint64_t global_offset_z;
  uint64_t local_id_table_ptr;
  uint32_t group_count_x;
  uint32_t group_count_y;
  uint32_t group_count_z;
  uint64_t rt_global_buffer_ptr;
  uint64_t assert_buffer_ptr;
  uint64_t scratch_descriptor_ptr;
  uint64_t sync_buffer_ptr;
  uint32_t enqueued_local_size_x;
  uint32_t enqueued_local_size_y;
  uint32_t enqueued_local_size_z;
};

/* The value type of the implicit arguments cache.  We want to store both
   the implicit arguments blob and its local ID table (as raw bytes).  */

typedef std::pair<gdb::byte_vector, gdb::byte_vector>
  implicit_args_value_pair;

/* Global cache to store implicit args and local IDs.
   Key: stringified "inferior num" + "implicit args address".
   This key is guarantied to be unique during the kernel dispatch.
   However, we currently do not have a means to identify the kernel
   dispatch.  Thus, the cache has to be cleared at every target resume.  */

std::unordered_map<std::string, implicit_args_value_pair> implicit_args_cache;

/* Return the reference to the entry in implicit_args_cache.
   If there is no entry yet, try to read it.
   Use this function to get the implicit arguments struct and local IDs.

   TP thread is used to find the address to the implicit args structure.
   We need to have the access to its registers and build the key to
   the cache based on its inferior number.  */

static implicit_args_value_pair &
intelgt_implicit_args_find_value_pair (gdbarch *gdbarch, thread_info *tp);

/* Return the real SIMD width of the thread TP.  */

static uint8_t
intelgt_get_hw_simd_width (gdbarch *gdbarch, thread_info *tp);

/* Return size of the prologue using
   `offset_to_skip_per_thread_data_load` from zeinfo.  */

static std::optional<uint32_t>
find_prologue_size_using_zeinfo (CORE_ADDR start_address);

/* Compute a kernel identifier string of PC using available zeinfo.  */

static std::string intelgt_get_kernel_fingerprint (gdbarch *gdbarch,
						   CORE_ADDR pc);

/* Read and write vectors on the stack while considering the SIMD
   vectorization.

   ADDR is the stack memory address.
   VALTYPE is the type of the vector.
   BUFF_READ is a non-NULL pointer to read data from when performing
   stack write.  It is NULL if we are performing a stack read.
   BUFF_WRITE is a non-NULL writable pointer that will contain the data
   read from the stack.  It is NULL if we are performing a stack write.

   The returned value is the stack address right after the vector
   reserved memory.  */

static CORE_ADDR fe_stack_handle_vector (CORE_ADDR addr, type *valtype,
					 const gdb_byte *buff_read,
					 gdb_byte *buff_write,
					 const unsigned int simd_width);

/* Read vector from the stack into BUFF.  */

static CORE_ADDR
fe_stack_read_vector (CORE_ADDR addr, type *valtype, gdb_byte *buff,
		      const unsigned int simd_width)
{
  return fe_stack_handle_vector (addr, valtype, nullptr, buff, simd_width);
}

/* Write vector from BUFF into the stack.  */

static CORE_ADDR
fe_stack_write_vector (CORE_ADDR addr, type *valtype, const gdb_byte *buff,
		       const unsigned int simd_width)
{
  return fe_stack_handle_vector (addr, valtype, buff, nullptr, simd_width);
}

/* Read and write small structures on the stack while considering
   the SIMD vectorization.

   ADDR is the stack memory address.
   VALTYPE is the type of the structure.
   BUFF_READ is a non-NULL pointer to read data from when performing
   stack write.  It is NULL if we are performing a stack read.
   BUFF_WRITE is a non-NULL writable pointer that will contain the data
   read from the stack.  It is NULL if we are performing a stack write.

   The returned value is the stack address right after the structure
   reserved memory.  */

static CORE_ADDR fe_stack_handle_small_struct (CORE_ADDR addr, type *valtype,
					       const gdb_byte *buff_read,
					       gdb_byte *buff_write,
					       const unsigned int simd_width);

/* Read small structure from the stack into BUFF.  */

static CORE_ADDR
fe_stack_read_small_struct (CORE_ADDR addr, type *valtype, gdb_byte *buff,
			    const unsigned int simd_width)
{
  return fe_stack_handle_small_struct (addr, valtype, nullptr, buff,
				       simd_width);
}

/* Write small structure from BUFF into the stack.  */

static CORE_ADDR
fe_stack_write_small_struct (CORE_ADDR addr, type *valtype,
			     const gdb_byte *buff,
			     const unsigned int simd_width)
{
  return fe_stack_handle_small_struct (addr, valtype, buff, nullptr,
				       simd_width);
}

/* Read and write up to 8 bytes on the stack while considering the SIMD
   vectorization.

   ADDR is the stack memory address.
   LEN is the length in bytes to read or write on the stack.
   BUFF_READ is a non-NULL pointer to read data from when performing
   stack write.  It is NULL if we are performing a stack read.
   BUFF_WRITE is a non-NULL writable pointer that will contain the data
   read from the stack.  It is NULL if we are performing a stack write.

   The returned value is the stack address right after the data
   reserved memory.  */

static CORE_ADDR fe_stack_handle_primitive (CORE_ADDR addr, int len,
					    const gdb_byte *buff_read,
					    gdb_byte *buff_write,
					    const unsigned int simd_width);

/* Read up to 8 bytes from the stack into BUFF.  */

static CORE_ADDR
fe_stack_read_primitive (CORE_ADDR addr, int len, gdb_byte *buff,
			 const unsigned int simd_width)
{
  return fe_stack_handle_primitive (addr, len, nullptr, buff, simd_width);
}

/* Write up to 8 bytes from BUFF into the stack.  */

static CORE_ADDR
fe_stack_write_primitive (CORE_ADDR addr, int len, const gdb_byte *buff,
			  const unsigned int simd_width)
{
  return fe_stack_handle_primitive (addr, len, buff, nullptr, simd_width);
}

/* Structure for GRF read / write handling.  */

struct grf_handler
{
public:
  grf_handler (uint32_t reg_size, regcache * regcache, unsigned int simd_width)
      : m_reg_size (reg_size), m_regcache (regcache), m_simd_width (simd_width)
  {
  }

  /* Read small structures from GRFs into BUFF.  */
  void read_small_struct (int regnum, type *valtype, gdb_byte *buff);

  /* Write small structures from BUFF into GRFs.  */
  void write_small_struct (int regnum, type *valtype, const gdb_byte *buff);

  /* Read vectors from GRFs into BUFF.  */
  void read_vector (int regnum, type *valtype, gdb_byte *buff);

  /* Write vectors from BUFF into GRFs.  */
  void write_vector (int regnum, type *valtype, const gdb_byte *buff);

  /* Read primitives from GRFs into BUFF.  */
  void read_primitive (int regnum, int len, gdb_byte *buff);

  /* Write primitives from BUFF into GRFs.  */
  void write_primitive (int regnum, int len, const gdb_byte *buff);

private:
  uint32_t m_reg_size;
  regcache *m_regcache;
  const unsigned int m_simd_width;

  /* Read and write small structures to GRF registers while considering
     the SIMD vectorization.

     REGNUM is the index of the first register for data storage.
     BUFF_READ is a non-NULL pointer to read data from when performing
     registers write.  It is NULL when performing registers read.
     BUFF_WRITE is a non-NULL writable pointer that will contain the data
     read from GRFs.  It is a NULL if we are performing registers write.
     VALTYPE is the type of the structure.  */

  void handle_small_struct (int regnum, const gdb_byte *buff_read,
			    gdb_byte *buff_write, type *valtype);

  /* Read and write vector values to GRF registers while considering the SIMD
     vectorization.

     REGNUM is the index of the first register for data storage.
     BUFF_READ is a non-NULL pointer to read data from when performing
     registers write.  It is NULL when performing registers read.
     BUFF_WRITE is a non-NULL writable pointer that will contain the data
     read from GRFs.  It is a NULL if we are performing registers write.
     VALTYPE is the type of the vector.  */

  void handle_vector (int regnum, const gdb_byte *buff_read,
		      gdb_byte *buff_write, type *valtype);

  /* Read and write up to 8 bytes to GRF registers while considering the SIMD
     vectorization.

     REGNUM is the index of the first register for data storage.
     BUFF_READ is a non-NULL pointer to read data from when performing
     registers write.  It is NULL when performing registers read.
     BUFF_WRITE is a non-NULL writable pointer that will contain the data
     read from GRFs.  It is a NULL if we are performing registers write.
     LEN is the length in bytes to read or write on the GRFs.  */

  void handle_primitive (int regnum, const gdb_byte *buff_read,
		       gdb_byte *buff_write, int len);
};

/* Read part of REGNUM at OFFSET into BUFFER.  The length of data to
   read is SIZE.  Consider using this helper function when reading
   subregisters of CR0, SR0, and R0.  */

static void
intelgt_read_register_part (readable_regcache *regcache, int regnum,
			    size_t offset, size_t size, gdb_byte *buffer,
			    const char *error_message)
{
  if (regnum == -1)
    error (_("%s  Unexpected reg num '-1'."), error_message);

  gdbarch *arch = regcache->arch ();
  const char *regname = gdbarch_register_name (arch, regnum);
  int regsize = register_size (arch, regnum);

  if (offset + size > regsize)
    error (_("%s[%ld:%ld] is outside the range of %s[%d:0]."),
	   regname, (offset + size - 1), offset, regname, (regsize - 1));

  gdb_byte *bytes = (gdb_byte *) alloca (size);
  gdb::array_view<gdb_byte> view (bytes, size);

  register_status reg_status
    = regcache->cooked_read_part (regnum, offset, view);

  if (reg_status == REG_UNAVAILABLE)
    throw_error (NOT_AVAILABLE_ERROR,
		 _("%s  Register %s (%d) is not available."),
		 error_message, regname, regnum);

  if (reg_status == REG_UNKNOWN)
    error (_("%s  Register %s (%d) is unknown."), error_message,
	   regname, regnum);

  extract_integer (gdb::make_array_view (buffer, size), view,
		   gdbarch_byte_order (arch), false);
}

/* Write BUFFER into part of REGNUM at OFFSET.  The length of data to
   read is SIZE.  */

static void
intelgt_write_register_part (regcache *regcache, int regnum,
			     size_t offset, size_t size,
			     const gdb_byte *buffer,
			     const char *error_message)
{
  if (regnum == -1)
    error (_("%s  Unexpected reg num '-1'."), error_message);

  gdbarch *arch = regcache->arch ();
  const char *regname = gdbarch_register_name (arch, regnum);
  int regsize = register_size (arch, regnum);

  if (offset + size > regsize)
    error (_("%s[%ld:%ld] is outside the range of %s[%d:0]."),
	   regname, (offset + size - 1), offset, regname, (regsize - 1));

  gdb_byte *bytes = (gdb_byte *) alloca (size);
  gdb::array_view<gdb_byte> view (bytes, size);

  extract_integer (view, gdb::make_array_view (buffer, size),
		   gdbarch_byte_order (arch), false);

  regcache->cooked_write_part (regnum, offset, view);
}

/* Helper functions to request and translate the device id/version.  */

static uint32_t get_device_id (inferior *inferior);
static uint32_t get_device_id (gdbarch *gdbarch);

static bool is_heapless (readable_regcache *regcache);

/* Intelgt memory handler to manage memory allocation and releasing of
   a target memory region.  We are using a linked list to keep track of
   memory blocks and serve the ALLOC request with the first-fit approach.

   This class is currently used to manage memory allocations of the scratch
   debug area.  */

class target_memory_allocator
{
  struct data_block
  {
    data_block (CORE_ADDR addr, size_t size, bool reserved, data_block *next)
      : addr (addr), size (size), reserved (reserved), next (next)
    {}
    /* Disable copying.  */
    data_block &operator= (const data_block &) = delete;
    data_block (const data_block &) = delete;

    /* Merge the NEXT block into this block and delete NEXT.  */
    void merge_with_next ()
    {
      if (next != nullptr)
	{
	  gdb_assert (!reserved && !next->reserved);

	  data_block *next_blk = next;
	  size += next_blk->size;
	  next = next_blk->next;
	  delete next_blk;
	}
      else
	dprintf ("Cannot apply merge to the last block.");
    }

    CORE_ADDR addr;
    size_t size;
    bool reserved;
    data_block *next;
  };

public:
  target_memory_allocator (CORE_ADDR start, size_t size)
  {
    blocks_list = new data_block (start, size, false, nullptr);
  }

  ~target_memory_allocator ()
  {
    /* Free up the list.  */
    data_block *head = blocks_list;
    while (head != nullptr)
      {
	data_block *current_blk = head;
	head = head->next;
	delete current_blk;
      }
  }

  /* Disable copying and delete default constructor.  */
  target_memory_allocator &operator= (const target_memory_allocator &)
    = delete;
  target_memory_allocator (const target_memory_allocator &) = delete;
  target_memory_allocator () = delete;

  /* Return the first fitting free block.  */
  CORE_ADDR alloc (size_t size) const
  {
    data_block *head = blocks_list;
    while (head != nullptr)
      {
	/* We found a larger fit block, split it.  */
	if (!head->reserved && (head->size > size))
	  {
	    data_block *new_free_block
	      = new data_block (head->addr + size,
				head->size - size, false, head->next);
	    head->size = size;
	    head->reserved = true;
	    head->next = new_free_block;
	    break;
	  }
	else if (!head->reserved && head->size == size)
	  {
	    /* No need to create a new block, just re-use this one.  */
	    head->reserved = true;
	    break;
	  }

	head = head->next;
      }

    if (head == nullptr)
      error (_("Failed to allocate %" PRIu64
	       " bytes in the debug scratch area."), (uint64_t) size);

    return head->addr;
  }

  void free (CORE_ADDR addr) const
  {
    data_block *head = blocks_list;
    data_block *prev_head = nullptr;
    while (head != nullptr)
      {
	/* The memory address does not belong to any block.  */
	if (addr < head->addr)
	  {
	    dprintf ("Cannot find the corresponding allocated memory in "
		     "scratch area: Addr %s",
		     paddress (current_inferior ()->arch (), addr));
	    head = nullptr;
	    break;
	  }

	if (head->addr == addr)
	  {
	    /* No need to do anything, the block is already free.  */
	    if (!head->reserved)
	      internal_error (_("Double free from the debug scratch area "
				"detected: Addr %s"),
			      paddress (current_inferior ()->arch (), addr));

	    head->reserved = false;
	    /* Merge adjacent free blocks.  */
	    if ((head->next != nullptr) && !head->next->reserved)
	      head->merge_with_next ();
	    if ((prev_head != nullptr) && !prev_head->reserved)
	      prev_head->merge_with_next ();
	    break;
	  }

	prev_head = head;
	head = head->next;
      }

    if (head == nullptr)
      internal_error (_("Failed to free memory from the debug scratch area: "
			"Addr %s"),
		      paddress (current_inferior ()->arch (), addr));
  }

private:
  /* Linked list of blocks ordered by increasing address.  */
  data_block *blocks_list;
};

struct intelgt_pseudo_register
{
  /* Pseudo-register name.  */
  std::string name;

  /* Register number of the matching raw register.  */
  int raw_regnum = -1;

  /* Offset in the raw register.  */
  uint32_t offset = 0;

  /* Pseudo-register type.  */
  type *reg_type = nullptr;

  /* True if pseudo-register is read-only.  */
  bool read_only = false;
};

/* The 'gdbarch_data' stuff specific for this architecture.  */

struct intelgt_gdbarch_data
{
  /* $r0 GRF register number.  */
  int r0_regnum = -1;
  /* $ce register number in the regcache.  */
  int ce_regnum = -1;
  /* Register number for the GRF containing function return value.  */
  int retval_regnum = -1;
  /* Register number for the control register.  */
  int cr0_regnum = -1;
  /* Register number for the state register.  */
  int sr0_regnum = -1;
  /* Register number for the instruction base virtual register.  */
  int isabase_regnum = -1;
  /* Register number for the general state base SBA register.  */
  int genstbase_regnum = -1;
  /* Register number for the DBG0 register.  */
  int dbg0_regnum = -1;
  /* Register number for the FC0 register.  */
  int fc0_regnum = -1;
  /* Register number for the FC1 register.  */
  int fc1_regnum = -1;
  /* Register number for the debugger scratch area.  */
  int dbgscrbase_regnum = -1;
  /* Register number for the size of debugger scratch area.  */
  int dbgscrsize_regnum = -1;
  /* Register number for the first MODE_FLAGS register.  */
  int mf0_regnum = -1;
  /* Assigned regnum ranges for DWARF regsets.  */
  regnum_range regset_ranges[intelgt::regset_count];
  /* Enabled pseudo-register for the current target description.  */
  std::vector<intelgt_pseudo_register> enabled_pseudo_regs;
  /* Debug area memory manager.  */
  target_memory_allocator *scratch_area = nullptr;

  /* Initialize ranges to -1 as "not-yet-set" indicator.  */
  intelgt_gdbarch_data ()
  {
    memset (&regset_ranges, -1, sizeof regset_ranges);
  }

  /* Return regnum where frame descriptors are stored.  */

  int
  framedesc_base_regnum ()
  {
    constexpr int max_grf_count = 512;
    constexpr int min_grf_count = 16;
    int grf_count = regset_ranges[intelgt::regset_grf].end
		    - regset_ranges[intelgt::regset_grf].start;
    if ((grf_count > max_grf_count) || (grf_count < min_grf_count))
      error (_("Cannot determine framedesc base regnum: "
	       "Unsupported GRF register count %d"), grf_count);

    uint32_t device_id = get_device_id (current_inferior ());
    intelgt::xe_version device_version = intelgt::get_xe_version (device_id);

    switch (device_version)
      {
      case intelgt::XE_HP:
      case intelgt::XE_HPG:
      case intelgt::XE_HPC:
	if (current_program_space->core_bfd ())
	  {
	    /* Corefile has only one target descriptor.  Since threads
	       may have different number of GRF registers, we must check
	       the count by reading the 'Large GRF' flag at CR0.0[13].  */
	    uint32_t cr0_0;
	    constexpr int large_grf_count = 256;
	    constexpr int small_grf_count = 128;
	    gdb_assert ((grf_count == small_grf_count)
			|| (grf_count == large_grf_count));
	    thread_info *curr_thread = inferior_thread ();
	    regcache *regcache = get_thread_regcache (curr_thread);
	    intelgt_read_register_part (regcache,
					this->cr0_regnum, 0, sizeof (uint32_t),
					(gdb_byte *) &cr0_0,
					_("Cannot determine GRF mode."));
	    int framedesc_regnum
	      = ((cr0_0 & (1 << 13)) ? large_grf_count : small_grf_count) - 1
		+ regset_ranges[intelgt::regset_grf].start;
	    return framedesc_regnum;
	  }

	[[fallthrough]];
      case intelgt::XE2:
      case intelgt::XE3:
	return regset_ranges[intelgt::regset_grf].end - 1;

      case intelgt::XE3P_XPC:
	return regset_ranges[intelgt::regset_grf].end
	       - ((grf_count == max_grf_count) ? 2 : 1);

      case intelgt::XE_INVALID:
	break;
      }

    error (_("Unexpected device id 0x%" PRIx32), device_id);
  }

  /* Return a structured type of the 'framedesc' register.

     The type of the 'framedesc' register is used to present the raw GRF
     register as a nice structure, with fields names, to the user.  */

  type *
  get_framedesc_type (regcache *regcache)
  {
    /* Cache the type of the framedesc user register individually.  */
    static type *framedesc_type_heapless = nullptr;
    static type *framedesc_type_heapful = nullptr;

    bool heapless = is_heapless (regcache);

    type *&framedesc_type
      = (heapless ? framedesc_type_heapless : framedesc_type_heapful);

    if (framedesc_type != nullptr)
      return framedesc_type;

    gdbarch *arch = regcache->arch ();
    const struct builtin_type *bt = builtin_type (arch);

    const static std::array<std::pair<const char *, type *>, 9> heapless_elems
      = {{{"be_fp", bt->builtin_int32},
	  {"<reserved>", bt->builtin_int32},
	  {"be_sp", bt->builtin_int32},
	  {"<reserved>", bt->builtin_int32},
	  {"return_ip", bt->builtin_int64},
	  {"return_callmask", bt->builtin_int32},
	  {"<reserved>", bt->builtin_int32},
	  {"fe_fp", bt->builtin_int64},
	  {"fe_sp", bt->builtin_int64}}};

    const static std::array<std::pair<const char *, type *>, 6> heapful_elems
      = {{{"return_ip", bt->builtin_int32},
	  {"return_callmask", bt->builtin_int32},
	  {"be_sp", bt->builtin_int32},
	  {"be_fp", bt->builtin_int32},
	  {"fe_fp", bt->builtin_int64},
	  {"fe_sp", bt->builtin_int64}}};

    const char *type_name
      = (heapless ? "framedesc_heapless" : "framedesc_heapful");
    framedesc_type = arch_composite_type (regcache->arch (), type_name,
					  TYPE_CODE_STRUCT);
    auto begin
      = (heapless ? heapless_elems.cbegin () : heapful_elems.cbegin ());
    auto end = (heapless) ? heapless_elems.cend () : heapful_elems.cend ();
    for (auto itr = begin; itr < end; ++itr)
      append_composite_type_field (framedesc_type, itr->first, itr->second);

    return framedesc_type;
  }

#if defined (HAVE_LIBIGA64)
  /* libiga context for disassembly.  */
  iga_context_t iga_ctx = nullptr;
#endif

  struct type *siginfo_type = nullptr;
};

static const registry<gdbarch>::key<intelgt_gdbarch_data>
    intelgt_gdbarch_data_handle;

static intelgt_gdbarch_data *
get_intelgt_gdbarch_data (gdbarch *gdbarch)
{
  intelgt_gdbarch_data *result = intelgt_gdbarch_data_handle.get (gdbarch);
  if (result == nullptr)
    result = intelgt_gdbarch_data_handle.emplace (gdbarch);
  return result;
}

/* Per-inferior cached data for the Intelgt target.  */

struct intelgt_inferior_data
{
  /* Device target id.  */
  uint32_t device_id = 0u;

  /* Buffer in debug area for an out-of-line step.  */
  std::optional<displaced_step_buffers> disp_step_buf;
};

static const registry<inferior>::key<intelgt_inferior_data>
  intelgt_inferior_data_handle;

/* Fetch the per-inferior data.  */

static intelgt_inferior_data *
get_intelgt_inferior_data (inferior *inf)
{
  intelgt_inferior_data *inf_data = intelgt_inferior_data_handle.get (inf);
  if (inf_data == nullptr)
    inf_data = intelgt_inferior_data_handle.emplace (inf);

  return inf_data;
}

/* The 'register_type' gdbarch method.  */

static type *
intelgt_register_type (gdbarch *gdbarch, int regno)
{
  type *typ = tdesc_register_type (gdbarch, regno);
  return typ;
}

static intelgt_pseudo_register *
intelgt_find_pseudo_register_by_number (gdbarch *gdbarch, int pseudo_regnum)
{
  intelgt_gdbarch_data *data = get_intelgt_gdbarch_data (gdbarch);

  int num_regs = gdbarch_num_regs (gdbarch);
  int index = pseudo_regnum - num_regs;

  gdb_assert (index >= 0);

  return &data->enabled_pseudo_regs[index];
}

/* Return whether the target is in heapless mode.  */

static bool
is_heapless (readable_regcache *regcache)
{
  gdbarch *gdbarch = regcache->arch ();
  intelgt_gdbarch_data *data = get_intelgt_gdbarch_data (gdbarch);
  if (data->mf0_regnum == -1)
    return false;

  /* We are interested in the first byte of MF0.  */
  gdb_byte mf0byte = 0x0;
  intelgt_read_register_part (regcache, data->mf0_regnum, 0, sizeof (gdb_byte),
			      &mf0byte, _("Cannot determine the heap mode."));

  /* The first bit of MF0 indicates heapless mode if set and heapful mode if
     clear.  */
  return (mf0byte & 0x1) == 0x1;
}

static int
intelgt_pseudo_register_num (gdbarch *arch, const char *name);

/* Convert a DWARF register number to a GDB register number.  This
   function requires for the register listing in the target
   description to be in the same order in each regeset as the
   intended DWARF numbering order.  Currently this is always
   holds true when gdbserver generates the target description.  */

static int
intelgt_dwarf_reg_to_regnum (gdbarch *gdbarch, int num)
{
  constexpr int ip = 0;
  constexpr int ce = 1;

  /* Register sets follow this format: [BEGIN, END), where BEGIN is inclusive
     and END is exclusive.  */
  constexpr regnum_range dwarf_nums[intelgt::regset_count] = {
    [intelgt::regset_sba] = { 5, 12 },
    [intelgt::regset_grf] = { 16, 272 },
    [intelgt::regset_addr] = { 272, 288 },
    [intelgt::regset_flag] = { 288, 304 },
    [intelgt::regset_acc] = { 304, 320 },
    [intelgt::regset_mme] = { 320, 336 },
  };

  /* DWARF GRF extension for 512-grf mode.  */
  constexpr regnum_range dwarf_nums_grf_ext = { 350, 606 };

  /* Number of SBA registers.  */
  constexpr size_t sba_dwarf_len = dwarf_nums[intelgt::regset_sba].end
    - dwarf_nums[intelgt::regset_sba].start;

  /* Map the DWARF register numbers of SBA registers to their names.
     Base number is dwarf_nums[intelgt::regset_sba].start.  */
  constexpr const char* sba_dwarf_reg_order[sba_dwarf_len] {
    "btbase",
    "scrbase0",
    "genstbase",
    "sustbase",
    "blsustbase",
    "blsastbase",
    "scrbase1"
  };

  intelgt_gdbarch_data *data = get_intelgt_gdbarch_data (gdbarch);

  if (num == ip)
    return intelgt_pseudo_register_num (gdbarch, "ip");
  if (num == ce)
    return data->ce_regnum;

  for (int regset = 0; regset < intelgt::regset_count; ++regset)
    if (num >= dwarf_nums[regset].start && num < dwarf_nums[regset].end)
      {
	if (regset == intelgt::regset_sba)
	  {
	    /* For SBA registers we first find out the name of the register
	       out of DWARF register number and then find the register number
	       corresponding to the name.  */
	    int sba_num = num - dwarf_nums[intelgt::regset_sba].start;
	    const char* name = sba_dwarf_reg_order [sba_num];

	    return user_reg_map_name_to_regnum (gdbarch, name, -1);
	  }
	else
	  {
	    int candidate = data->regset_ranges[regset].start + num
	      - dwarf_nums[regset].start;

	    if (candidate < data->regset_ranges[regset].end)
	      return candidate;
	  }
      }

  if (num >= dwarf_nums_grf_ext.start && num < dwarf_nums_grf_ext.end)
    {
      /* Handle the DWARF GRF extension register numbers.

	 In 512-GRF mode, DWARF registers are organized into two distinct
	 sets, whereas actual registers are received from target in a
	 single batch (r0..r511).  This section maps DWARF registers in
	 the extended GRF range starting from r256 onward, complementing
	 the initial set of DWARF GRFs processed earlier.  */

      int candidate = (num
		       - dwarf_nums_grf_ext.start
		       + dwarf_nums[intelgt::regset_grf].end
		       - dwarf_nums[intelgt::regset_grf].start
		       + data->regset_ranges[intelgt::regset_grf].start);

      if (candidate < data->regset_ranges[intelgt::regset_grf].end)
	return candidate;
    }

  return -1;
}

/* Return the dispatch mask of the thread TP.  */

static lanes_mask_t
intelgt_dispatch_mask (gdbarch *gdbarch, thread_info *tp)
{
  intelgt_gdbarch_data *data = get_intelgt_gdbarch_data (gdbarch);
  regcache *regcache = get_thread_regcache (tp);

  uint32_t sr0_2 = 0;
  /* The dispatch mask is SR0.2, SR0 elements are 4 byte wide.  */
  intelgt_read_register_part (regcache, data->sr0_regnum,
			      sizeof (uint32_t) * 2, sizeof (sr0_2),
			      (gdb_byte *) &sr0_2,
			      _("Failed to read the dispatch mask."));

  dprintf ("sr0_2: %x", sr0_2);
  intelgt::xe_version device_version
    = intelgt::get_xe_version (get_device_id (tp->inf));
  if (device_version == intelgt::XE_HP || device_version == intelgt::XE_HPG)
    {
      /* The higher bits of dmask are undefined if they are outside the
	 SIMD width.  Clear them explicitly.  */
      unsigned int width = 0;
      try
	{
	  width = intelgt_get_hw_simd_width (gdbarch, tp);
	}
      catch (const gdb_exception_error &e)
	{
	  /* If we failed to read the hardware SIMD width, it is
	     most probably a bug in the runtime.  We do not throw here,
	     as then many commands would fail on intelgt target.  Print
	     a warning to make the failure noticeable.  */
	  warning (_("Failed to read the hardware SIMD width: %s.  SIMD lanes"
		     " might be displayed inaccurately."), e.what ());
	  width = tp->get_simd_width ();
	}

      uint64_t width_mask = (1ull << width) - 1;
      dprintf ("width: %d, width_mask: %lx", width, width_mask);

      sr0_2 &= width_mask;
    }

  return sr0_2;
}

/* Return active lanes mask for the specified thread TP.  */

static lanes_mask_t
intelgt_active_lanes_mask (struct gdbarch *gdbarch, thread_info *tp)
{
  gdb_assert (!tp->executing ());

  if (tp->is_unavailable ())
    return 0x0u;

  intelgt_gdbarch_data *data = get_intelgt_gdbarch_data (gdbarch);
  regcache *thread_regcache = get_thread_regcache (tp);

  /* Default to zero if the CE register is not available.  This may
     happen if TP is not available.  */
  ULONGEST ce = 0ull;
  regcache_cooked_read_unsigned (thread_regcache, data->ce_regnum,
				 &ce);

  /* The higher bits of CE are undefined if they are outside the
     dispatch mask range.  Clear them explicitly using the dispatch
     mask.  */
  lanes_mask_t dispatch_mask = ~0ull;
  try
    {
      dispatch_mask = intelgt_dispatch_mask (gdbarch, tp);
    }
  catch (const gdb_exception_error &e)
    {
      /* We failed to read the dispatch mask.  Keep it as a warning, as
	 the debugger might still be usable.  */
      warning (_("%s.  SIMD lanes might be displayed inaccurately."),
	       e.what ());
    }

  dprintf ("ce: 0x%lx, dmask: 0x%" PRI_lanes_mask, ce, dispatch_mask);

  return ce & dispatch_mask;
}

/* Return the PC of the first real instruction.  */

static CORE_ADDR
intelgt_skip_prologue (gdbarch *gdbarch, CORE_ADDR start_pc)
{
  dprintf ("start_pc: %lx", start_pc);
  CORE_ADDR func_addr;

  /* Find the end of prologue using SAL.  */
  if (find_pc_partial_function (start_pc, nullptr, &func_addr, nullptr))
    {
      CORE_ADDR post_prologue_pc
       = skip_prologue_using_sal (gdbarch, func_addr);

      dprintf ("post prologue pc: %lx", post_prologue_pc);

      if (post_prologue_pc != 0)
	return post_prologue_pc;
    }

  /* Find the end of prologue using zeinfo.  */
  auto prologue_size = find_prologue_size_using_zeinfo (start_pc);
  if (prologue_size.has_value ())
    {
      CORE_ADDR post_prologue_pc = start_pc + *prologue_size;
      dprintf ("post prologue pc with offset from zeinfo: %lx",
	       post_prologue_pc);
      return post_prologue_pc;
    }

  /* Could not find the end of prologue.  */
  return start_pc;
}

static bool is_a_promotable_small_struct (type *arg_type, int max_size);

/* Implementation of gdbarch's return_value_as_value method.  */

static enum return_value_convention
intelgt_return_value_as_value (gdbarch *gdbarch, value *function,
			       type *valtype, regcache *regcache,
			       value **read_value, const gdb_byte *writebuf)
{
  dprintf ("return type length %ld", valtype->length ());
  gdb_assert (inferior_ptid != null_ptid);

  if (writebuf != nullptr)
    error (_("intelgt target does not support the return command"));

  gdb_byte *readbuf = nullptr;
  if (read_value != nullptr)
    {
      *read_value = value::allocate (valtype);
      readbuf = (*read_value)->contents_raw ().data ();
    }

  int address_size_byte = gdbarch_addr_bit (gdbarch) / 8;
  CORE_ADDR function_pc = function->address ();
  const unsigned int simd_width = get_simd_width_for_pc (function_pc);
  constexpr int max_primitive_size = 8;

  /* The vectorized return value is stored at this register and onwards.  */
  int retval_regnum = get_intelgt_gdbarch_data (gdbarch)->retval_regnum;
  unsigned int retval_size = register_size (gdbarch, retval_regnum);
  int type_length = valtype->length ();
  auto grf = grf_handler (retval_size, regcache, simd_width);
  bool is_promotable_struct
    = is_a_promotable_small_struct (valtype, PROMOTABLE_STRUCT_MAX_SIZE);

  /* Non-promotable structs are stored by reference.  The return value
     register contains a vectorized sequence of memory addresses.  */
  if (class_or_union_p (valtype) && !is_promotable_struct)
    {
      if (readbuf != nullptr)
	{
	  /* Read the address to a temporary buffer.  */
	  CORE_ADDR addr = 0;
	  grf.read_primitive (retval_regnum, address_size_byte,
			      (gdb_byte *) &addr);
	  /* Read the value to the resulting buffer.  */
	  int err = target_read_memory (addr, readbuf, type_length);
	  if (err != 0)
	      error ("Failed to read the returned struct of type %s of "
		     "length %d at address %s.",
		     TYPE_SAFE_NAME (valtype), type_length,
		     paddress (gdbarch, addr));
	}

      return RETURN_VALUE_ABI_RETURNS_ADDRESS;
    }

  /* Promotable structures and vectors are returned by values on registers.
     In case the GRFs space is not sufficient, the return by value takes place
     on the stack, at the end of the caller frame.  */
  if (type_length * simd_width
      <= INTELGT_MAX_GRF_REGS_FOR_RET * retval_size)
    {
      /* Return value can fit in the GRF registers.  */
      if (readbuf == nullptr)
	return RETURN_VALUE_REGISTER_CONVENTION;

      /* Read the return values from GRFs.  */
      if (is_promotable_struct)
	grf.read_small_struct (retval_regnum, valtype, readbuf);
      else if (valtype->is_vector ())
	grf.read_vector (retval_regnum, valtype, readbuf);
      else if (type_length <= max_primitive_size)
	grf.read_primitive (retval_regnum, type_length, readbuf);

      return RETURN_VALUE_REGISTER_CONVENTION;
    }
  else
    {
      /* Return value is returned on the stack.  */
      if (readbuf == nullptr)
	return RETURN_VALUE_ABI_RETURNS_ADDRESS;

      /* The return address of the returned value is deduced from the caller
	 FE_SP.  Return address = FE_SP - (vectorized and aligned return
	 type length).  */
      intelgt_gdbarch_data *data = get_intelgt_gdbarch_data (gdbarch);
      const int framedesc_regnum = data->framedesc_base_regnum ();
      struct_elt elt
	= lookup_struct_elt (data->get_framedesc_type (regcache), "fe_sp", 0);
      CORE_ADDR addr = 0;
      intelgt_read_register_part (regcache, framedesc_regnum, elt.offset / 8,
				  elt.field->type ()->length (),
				  (gdb_byte *) &addr,
				  _("Cannot read fe_sp from framedesc."));

      CORE_ADDR reserved_struct_memory = align_up (type_length * simd_width,
						   OWORD_SIZE);
      if (addr < reserved_struct_memory)
	error (_("Invalid stack address of return value: %s"),
	       paddress (gdbarch, addr));
      addr -= reserved_struct_memory;

      /* Read the returned value from the stack.  */
      if (is_promotable_struct)
	fe_stack_read_small_struct (addr, valtype, readbuf, simd_width);
      else if (valtype->is_vector ())
	fe_stack_read_vector (addr, valtype, readbuf, simd_width);
      else if (type_length <= max_primitive_size)
	fe_stack_read_primitive (addr, type_length, readbuf, simd_width);

      return RETURN_VALUE_ABI_RETURNS_ADDRESS;
    }
}

static void
intelgt_init_reg (gdbarch *gdbarch, int regnum, dwarf2_frame_state_reg *reg,
		  const frame_info_ptr &this_frame)
{
  int ip_regnum = intelgt_pseudo_register_num (gdbarch, "ip");

  if (regnum == ip_regnum)
    reg->how = DWARF2_FRAME_REG_RA;
  else if (regnum == gdbarch_sp_regnum (gdbarch))
    reg->how = DWARF2_FRAME_REG_CFA;
}

/* A helper function that returns the value of the ISABASE register.  */

static CORE_ADDR
intelgt_get_isabase (readable_regcache *regcache)
{
  gdbarch *gdbarch = regcache->arch ();
  intelgt_gdbarch_data *data = get_intelgt_gdbarch_data (gdbarch);
  gdb_assert (data->isabase_regnum != -1);

  uint64_t isabase = 0;
  if (regcache->cooked_read (data->isabase_regnum, &isabase) != REG_VALID)
    throw_error (NOT_AVAILABLE_ERROR,
		 _("Register %d (isabase) is not available"),
		 data->isabase_regnum);
  return isabase;
}

/* The 'unwind_pc' gdbarch method.  */

static CORE_ADDR
intelgt_unwind_pc (gdbarch *gdbarch, const frame_info_ptr &next_frame)
{
  uint32_t device_id = get_device_id (gdbarch);
  intelgt::xe_version device_version = intelgt::get_xe_version (device_id);

  switch (device_version)
    {
    case intelgt::XE_HP:
    case intelgt::XE_HPG:
    case intelgt::XE_HPC:
    case intelgt::XE2:
    case intelgt::XE3:
      {
	/* Use ip register here, as IGC uses 32bit values (pc is 64bit).  */
	int ip_regnum = intelgt_pseudo_register_num (gdbarch, "ip");
	CORE_ADDR prev_ip = frame_unwind_register_unsigned (next_frame,
							    ip_regnum);
	dprintf ("prev_ip: %lx", prev_ip);

	/* Program counter is $ip + $isabase.  */
	intelgt_gdbarch_data *data = get_intelgt_gdbarch_data (gdbarch);
	gdb_assert (data->isabase_regnum != -1);
	CORE_ADDR isabase
	  = frame_unwind_register_unsigned (next_frame,
					    data->isabase_regnum);

	return isabase + prev_ip;
      }

    case intelgt::XE3P_XPC:
      {
	/* The heap mode does not change during the kernel execution,
	   it should be safe to determine the mode using the current regcache.
	   In heapless mode, we have PC = IP.  */
	int ip_regnum = intelgt_pseudo_register_num (gdbarch, "ip");
	CORE_ADDR prev_ip = frame_unwind_register_unsigned (next_frame,
							    ip_regnum);
	regcache *regcache = get_thread_regcache (inferior_thread ());
	if (is_heapless (regcache))
	  {
	    dprintf ("prev_ip: %s", paddress (gdbarch, prev_ip));
	    return prev_ip;
	  }

	/* In heapful mode, IP is stored as a 32b address,
	   we have PC = IP + ISABASE.

	   When unwinding the IP register, a 64-bit address is read.
	   However, in heapful mode, we must truncate this to a 32-bit
	   address to match the IP storage format.  */
	prev_ip = (uint32_t) prev_ip;
	dprintf ("prev_ip: %s", paddress (gdbarch, prev_ip));

	CORE_ADDR isabase = intelgt_get_isabase (regcache);
	return isabase + prev_ip;
      }

    case intelgt::XE_INVALID:
      break;
    }

  error (_("Unexpected device id 0x%" PRIx32), device_id);
}

/* Frame unwinding.  */

static void
intelgt_frame_this_id (const frame_info_ptr &this_frame,
		       void **this_prologue_cache,
		       frame_id *this_id)
{
  /* FIXME: Assembly-level unwinding for intelgt is not available at
     the moment.  Stop at the first frame.  */
  *this_id = outer_frame_id;
}

static const struct frame_unwind_legacy intelgt_unwinder =
  {
    "intelgt prologue",
    NORMAL_FRAME,			/* type */
    FRAME_UNWIND_ARCH,
    default_frame_unwind_stop_reason,	/* stop_reason */
    intelgt_frame_this_id,		/* this_id */
    nullptr,				/* prev_register */
    nullptr,				/* unwind_data */
    default_frame_sniffer,		/* sniffer */
    nullptr,				/* dealloc_cache */
  };


/* The memory_insert_breakpoint gdbarch method.  */

static int
intelgt_memory_insert_breakpoint (gdbarch *gdbarch, struct bp_target_info *bp)
{
  dprintf ("req ip: %s", paddress (gdbarch, bp->reqstd_address));

  /* Ensure that we have enough space in the breakpoint.  */
  static_assert (intelgt::MAX_INST_LENGTH <= BREAKPOINT_MAX);

  gdb_byte inst[intelgt::MAX_INST_LENGTH];
  int err = target_read_memory (bp->reqstd_address, inst,
				intelgt::MAX_INST_LENGTH);
  if (err != 0)
    {
      /* We could fall back to reading a full and then a compacted
	 instruction but I think we should rather allow short reads than
	 having the caller try smaller and smaller sizes.  */
      dprintf ("Failed to read memory at %s (%s).",
	       paddress (gdbarch, bp->reqstd_address), strerror (err));
      return err;
    }

  bp->placed_address = bp->reqstd_address;
  uint32_t device_id = get_device_id (current_inferior ());
  bp->shadow_len = intelgt::inst_length (inst, device_id);

  /* Make a copy before we set the breakpoint so we can restore the
     original instruction when removing the breakpoint again.

     This isn't strictly necessary but it saves one target access.  */
  memcpy (bp->shadow_contents, inst, bp->shadow_len);

  const bool already = intelgt::set_breakpoint (inst, device_id);
  if (already)
    {
      /* Warn if the breakpoint bit is already set.

	 There is still a breakpoint, probably hard-coded, and it should
	 still trigger and we're still able to step over it.  It's just
	 not our breakpoint.  */
      warning (_("Using permanent breakpoint at %s."),
	       paddress (gdbarch, bp->placed_address));

      /* There's no need to write the unmodified instruction back.  */
      return 0;
    }

  err = target_write_raw_memory (bp->placed_address, inst, bp->shadow_len);
  if (err != 0)
    dprintf ("Failed to insert breakpoint at %s (%s).",
	     paddress (gdbarch, bp->placed_address), strerror (err));

  return err;
}

/* The memory_remove_breakpoint gdbarch method.  */

static int
intelgt_memory_remove_breakpoint (gdbarch *gdbarch, struct bp_target_info *bp)
{
  dprintf ("req ip: %s, placed ip: %s",
	   paddress (gdbarch, bp->reqstd_address),
	   paddress (gdbarch, bp->placed_address));

  /* Warn if we're inserting a permanent breakpoint.  */
  uint32_t device_id = get_device_id (current_inferior ());
  if (intelgt::has_breakpoint (bp->shadow_contents, device_id))
    warning (_("Re-inserting permanent breakpoint at %s."),
	     paddress (gdbarch, bp->placed_address));

  /* See comment in mem-break.c on write_inferior_memory.  */
  int err = target_write_raw_memory (bp->placed_address, bp->shadow_contents,
				     bp->shadow_len);
  if (err != 0)
    dprintf ("Failed to remove breakpoint at %s (%s).",
	     paddress (gdbarch, bp->placed_address), strerror (err));

  return err;
}

/* The program_breakpoint_here_p gdbarch method.  */

static bool
intelgt_program_breakpoint_here_p (gdbarch *gdbarch, CORE_ADDR pc)
{
  dprintf ("pc: %s", paddress (gdbarch, pc));

  gdb_byte inst[intelgt::MAX_INST_LENGTH];
  int err = target_read_memory (pc, inst, intelgt::MAX_INST_LENGTH);
  if (err != 0)
    {
      /* We could fall back to reading a full and then a compacted
	 instruction but I think we should rather allow short reads than
	 having the caller try smaller and smaller sizes.  */
      dprintf ("Failed to read memory at %s (%s).",
	       paddress (gdbarch, pc), strerror (err));
      return err;
    }

  uint32_t device_id = get_device_id (current_inferior ());
  const bool is_bkpt = intelgt::has_breakpoint (inst, device_id);

  dprintf ("%sbreakpoint found.", is_bkpt ? "" : "no ");

  return is_bkpt;
}

/* The 'breakpoint_kind_from_pc' gdbarch method.
   This is a required gdbarch function.  */

static int
intelgt_breakpoint_kind_from_pc (gdbarch *gdbarch, CORE_ADDR *pcptr)
{
  dprintf ("*pcptr: %lx", *pcptr);

  return intelgt::BP_INSTRUCTION;
}

/* The 'sw_breakpoint_from_kind' gdbarch method.  */

static const gdb_byte *
intelgt_sw_breakpoint_from_kind (gdbarch *gdbarch, int kind, int *size)
{
  dprintf ("kind: %d", kind);

  /* We do not support breakpoint instructions.

     We use breakpoint bits in instructions, instead.  See
     intelgt_memory_insert_breakpoint.  */
  *size = 0;
  return nullptr;
}

#if defined (HAVE_LIBIGA64)
/* Map CORE_ADDR to symbol names for jump labels in an IGA disassembly.  */

static const char *
intelgt_disasm_sym_cb (int addr, void *ctx)
{
  disassemble_info *info = (disassemble_info *) ctx;
  symbol *sym = find_pc_function (addr + (uintptr_t) info->private_data);
  return sym ? sym->linkage_name () : nullptr;
}
#endif /* defined (HAVE_LIBIGA64)  */

/* Print one instruction from MEMADDR on INFO->STREAM.  */

static int
intelgt_print_insn (bfd_vma memaddr, struct disassemble_info *info)
{
#if !defined (HAVE_LIBIGA64)
  gdb_printf (_("\nDisassemble feature not available: libiga64 "
		"is missing.\n"));
  return -1;
#else
  gdb_disassemble_info *di
    = static_cast<gdb_disassemble_info *> (info->application_data);
  struct gdbarch *gdbarch = di->arch ();

  iga_context_t iga_ctx = get_intelgt_gdbarch_data (gdbarch)->iga_ctx;
  if (iga_ctx == nullptr)
    {
      gdb_printf (_("\nDisassemble feature not available: libiga64 "
		    "context is invalid.\n"));
      return -1;
    }

  bfd_byte insn[intelgt::MAX_INST_LENGTH];

  int status = (*info->read_memory_func) (memaddr, insn,
					  intelgt::COMPACT_INST_LENGTH,
					  info);
  if (status != 0)
    {
      /* Aborts disassembling with a memory_error exception.  */
      (*info->memory_error_func) (status, memaddr, info);
      return -1;
    }
  uint32_t device_id = get_device_id (current_inferior ());
  unsigned int length = intelgt::inst_length (insn, device_id);
  if (length == intelgt::MAX_INST_LENGTH)
    {
      status = (*info->read_memory_func) (memaddr, insn,
					  intelgt::MAX_INST_LENGTH, info);
      if (status != 0)
	{
	  /* Aborts disassembling with a memory_error exception.  */
	  (*info->memory_error_func) (status, memaddr, info);
	  return -1;
	}
    }

  char *dbuf;
  iga_disassemble_options_t dopts = IGA_DISASSEMBLE_OPTIONS_INIT ();
  iga_status_t iga_status
    = iga_context_disassemble_instruction (iga_ctx, &dopts, insn,
					   intelgt_disasm_sym_cb,
					   info, &dbuf);
  if (iga_status != IGA_SUCCESS)
    return -1;

  (*info->fprintf_func) (info->stream, "%s", dbuf);

  return length;
#endif /* defined (HAVE_LIBIGA64)  */
}

/* Implementation of `address_class_type_flags_to_name' gdbarch method
   as defined in gdbarch.h.  */

static const char*
intelgt_address_class_type_flags_to_name (struct gdbarch *gdbarch,
					  type_instance_flags type_flags)
{
  enum intelgt::address_space aspace = (enum intelgt::address_space)
    address_class_from_type_instance_flags (type_flags);
  switch (aspace)
    {
    case intelgt::ASPACE_GLOBAL:
      return nullptr;

    case intelgt::ASPACE_SLM:
      return intelgt::ASPACE_STR_SLM;
    }

  warning (_("Unknown address class: %u."), aspace);
  return nullptr;
}

/* Implementation of `address_class_type_flags' gdbarch method.

   This method maps DW_AT_address_class attributes to a
   type_instance_flag_value.  */
static type_instance_flags
intelgt_address_class_type_flags (int byte_size, int dwarf2_addr_class)
{
  enum intelgt::address_space aspace = (enum intelgt::address_space)
    dwarf2_addr_class;
  switch (aspace)
    {
    case intelgt::ASPACE_GLOBAL:
    case intelgt::ASPACE_SLM:
      return type_instance_flags_from_address_class (aspace);
    }

  warning (_("Unknown address class: %u."), aspace);
  return 0;
}

/* Implementation of `address_class_name_to_type_flags' gdbarch method,
   as defined in gdbarch.h.  */

static bool
intelgt_address_class_name_to_type_flags (struct gdbarch *gdbarch,
					  const char* name,
					  type_instance_flags *type_flags_ptr)
{
  if (strcmp (name, intelgt::ASPACE_STR_SLM) == 0)
    {
      *type_flags_ptr
	= type_instance_flags_from_address_class (intelgt::ASPACE_SLM);
      return true;
    }
  else
    return false;
}

/* Implementation of `translate_address' gdbarch method, as defined in
   gdbarch.h.  */

static CORE_ADDR
intelgt_translate_address (struct gdbarch *gdbarch,
			   type_instance_flags type_flags, CORE_ADDR addr,
			   unsigned int *addr_space_ptr)
{
  enum intelgt::address_space aspace = (enum intelgt::address_space)
    address_class_from_type_instance_flags (type_flags);
  switch (aspace)
    {
    case intelgt::ASPACE_GLOBAL:
    case intelgt::ASPACE_SLM:
      *addr_space_ptr = aspace;
      return addr;
    }

  warning (_("Unknown address class: %u."), aspace);
  *addr_space_ptr = 0;
  return addr;
}

/* Implementation of `cast_address_class_pointer' gdbarch method, as
   defined in gdbarch.h.  */

static CORE_ADDR
intelgt_cast_address_class_pointer (gdbarch *gdbarch,
				    unsigned int from_aclass,
				    CORE_ADDR address,
				    unsigned int to_aclass)
{
  switch (from_aclass)
    {
    case intelgt::ASPACE_GLOBAL:
      switch (to_aclass)
	{
	case intelgt::ASPACE_GLOBAL:
	  return address;

	case intelgt::ASPACE_SLM:
	  /* Check that the generic address has the SLM tag.  */
	  if (((address >> 61) & 0x7ul) != 0x2ul)
	    error (_("Generic pointer does not point to SLM."));

	  /* Clean the upper 32 bits.  SLM pointers are 32-bit.  */
	  address &= 0xFFFFFFFFul;
	  return address;
	}

      error (_("Casting to unrecognized address class %d."),
	     to_aclass);

    case intelgt::ASPACE_SLM:
      switch (to_aclass)
	{
	case intelgt::ASPACE_GLOBAL:
	  /* Clean the upper 32 bits.  */
	  address &= 0xFFFFFFFFul;
	  /* Add the SLM tag.  */
	  address |= (0x2ULL << 61);
	  return address;

	case intelgt::ASPACE_SLM:
	  return address;
	}

      error (_("Casting to unrecognized address class %d."),
	     to_aclass);
    }

  error (_("Casting from unrecognized address class %d."),
	 from_aclass);
}

/* Utility function to lookup the pseudo-register number by name.  Exact
   amount of pseudo-registers may differ and thus fixed constants can't be
   used for this.  */

static int
intelgt_pseudo_register_num (gdbarch *arch, const char *name)
{
  intelgt_gdbarch_data *data = get_intelgt_gdbarch_data (arch);

  auto iter
    = std::find_if (data->enabled_pseudo_regs.begin (),
		    data->enabled_pseudo_regs.end (),
		    [name] (const intelgt_pseudo_register &ptype)
		    {
		      return ptype.name == name;
		    });

  if (iter == data->enabled_pseudo_regs.end ())
    error ("Invalid pseudo-register '%s'", name);

  int index = std::distance (data->enabled_pseudo_regs.begin (), iter);
  return index + gdbarch_num_regs (arch);
}

static CORE_ADDR
intelgt_read_pc (readable_regcache *regcache)
{
  gdbarch *arch = regcache->arch ();
  intelgt_gdbarch_data *data = get_intelgt_gdbarch_data (arch);

  uint32_t device_id = get_device_id (arch);
  intelgt::xe_version device_version = intelgt::get_xe_version (device_id);

  switch (device_version)
    {
    case intelgt::XE_HP:
    case intelgt::XE_HPG:
    case intelgt::XE_HPC:
    case intelgt::XE2:
    case intelgt::XE3:
      {
	/* Instruction pointer is stored in CR0.2.  */
	uint32_t ip;
	intelgt_read_register_part (regcache, data->cr0_regnum,
				    sizeof (uint32_t) * 2, sizeof (uint32_t),
				    (gdb_byte *) &ip, _("Cannot compute PC."));

	/* Program counter is $ip + $isabase.  */
	CORE_ADDR isabase = intelgt_get_isabase (regcache);
	return isabase + ip;
      }
    case intelgt::XE3P_XPC:
      {
	bool heapless = is_heapless (regcache);
	int ip_size = (heapless ? sizeof (uint64_t) : sizeof (uint32_t));
	/* Instruction pointer is stored in CR0.{2,3} in heapless mode,
	   and in CR0.2 in heapful mode.  */
	uint64_t ip = 0x0;
	intelgt_read_register_part (
	  regcache, data->cr0_regnum, sizeof (uint32_t) * 2, ip_size,
	  (gdb_byte *) &ip, _("Cannot compute PC."));

	/* Heapless: PC = IP (8 bytes).
	   Heapful: PC = IP (4 bytes) + ISABASE.  */
	return (CORE_ADDR) ip
	       + (heapless ? 0x0 : intelgt_get_isabase (regcache));
      }

    case intelgt::XE_INVALID:
      break;
    }

  error (_("Unexpected device id 0x%" PRIx32), device_id);
}

static void
intelgt_write_pc (struct regcache *regcache, CORE_ADDR pc)
{
  gdbarch *arch = regcache->arch ();
  uint32_t device_id = get_device_id (arch);
  intelgt::xe_version device_version = intelgt::get_xe_version (device_id);

  intelgt_gdbarch_data *data = get_intelgt_gdbarch_data (arch);

  switch (device_version)
    {
    case intelgt::XE_HP:
    case intelgt::XE_HPG:
    case intelgt::XE_HPC:
    case intelgt::XE2:
    case intelgt::XE3:
      {
	/* Program counter is $ip + $isabase, can only modify $ip.  Need
	   to ensure that the new value fits within $ip modification range
	   and propagate the write accordingly.  */
	CORE_ADDR isabase = intelgt_get_isabase (regcache);
	if (pc < isabase || pc > isabase + UINT32_MAX)
	  error (_("Can't update $pc to value %s, out of range"),
		 paddress (arch, pc));
	/* Instruction pointer is stored in CR0.2.  */
	uint32_t ip = pc - isabase;
	intelgt_write_register_part (regcache, data->cr0_regnum,
				     sizeof (uint32_t) * 2,
				     sizeof (uint32_t), (gdb_byte *) &ip,
				     _("Cannot write IP into CR0."));
	return;
      }
    case intelgt::XE3P_XPC:
      {
	/* Heapless: PC = IP (8 bytes).
	   Heapful: PC = IP (4 bytes) + ISABASE.  */

	bool heapless = is_heapless (regcache);
	int ip_size = (heapless ? sizeof (uint64_t) : sizeof (uint32_t));
	uint64_t ip = pc;
	if (!heapless)
	  {
	    /* In heapful mode, program counter is $ip + $isabase, can
	       only modify $ip.  Need to ensure that the new value fits
	       within $ip modification range and propagate the write
	       accordingly.  */
	    CORE_ADDR isabase = intelgt_get_isabase (regcache);
	    if (pc < isabase || pc > isabase + UINT32_MAX)
	      error (_("Can't update $pc to value 0x%lx, out of range"), pc);

	    ip = pc - isabase;
	  }

	/* Write instruction pointer to CR0.{2,3} in heapless and to CR0.2
	   in heapful.  */
	intelgt_write_register_part (regcache, data->cr0_regnum,
				     sizeof (uint32_t) * 2,
				     ip_size, (gdb_byte *) &ip,
				     _("Cannot write IP into CR0."));
	return;
      }

    case intelgt::XE_INVALID:
      break;
    }

  error (_("Unexpected device id 0x%" PRIx32), device_id);
}

/* Return the name of pseudo-register REGNUM.  */

static const char *
intelgt_pseudo_register_name (gdbarch *arch, int regnum)
{
  intelgt_pseudo_register *ptype
    = intelgt_find_pseudo_register_by_number (arch, regnum);

  return ptype->name.c_str ();
}

/* Return the GDB type object for the "standard" data type of data in
   pseudo-register REGNUM.  */

static type *
intelgt_pseudo_register_type (gdbarch *arch, int regnum)
{
  intelgt_pseudo_register *ptype
    = intelgt_find_pseudo_register_by_number (arch, regnum);

  return ptype->reg_type;
}

/* Read the value of a pseudo-register REGNUM.  */

static struct value *
intelgt_pseudo_register_read_value (gdbarch *arch,
				    const frame_info_ptr &next_frame,
				    int pseudo_regnum)
{
  intelgt_pseudo_register *ptype
    = intelgt_find_pseudo_register_by_number (arch, pseudo_regnum);

  gdb_assert (ptype->raw_regnum != -1);

  uint32_t device_id = get_device_id (current_inferior ());
  intelgt::xe_version device_version = intelgt::get_xe_version (device_id);

  switch (device_version)
    {
    case intelgt::XE_HP:
    case intelgt::XE_HPG:
    case intelgt::XE_HPC:
    case intelgt::XE2:
    case intelgt::XE3:
      {
	int regsize = register_size (arch, pseudo_regnum);

	gdb_assert (regsize + ptype->offset
		    <= register_size (arch, ptype->raw_regnum));

	return pseudo_from_raw_part (next_frame, pseudo_regnum,
				     ptype->raw_regnum, ptype->offset);
      }

    case intelgt::XE3P_XPC:
      if (ptype->name == "ip")
	{
	  /* Instruction pointer is stored in CR0.2 in heapful mode, and
	     in CR0.{2,3} in heapless mode (64bit address).  CR0 elements
	     are 4 byte wide.  */
	  regcache *regcache = get_thread_regcache (inferior_thread ());
	  int ip_size = (is_heapless (regcache) ? sizeof (uint64_t)
						: sizeof (uint32_t));

	  /* Read CR0 directly from regcache.  */
	  value *cr0 = regcache->cooked_read_value (ptype->raw_regnum);
	  value *result = value::allocate_register (next_frame, pseudo_regnum);
	  int cr0_size = register_size (arch, ptype->raw_regnum);
	  if (ip_size + 2 * sizeof (uint32_t) > cr0_size)
	    error (_("Cannot read IP register: IP size %d, CR0 size %d"),
		   ip_size, cr0_size);
	  cr0->contents_copy (result, 0, 2 * sizeof (uint32_t), ip_size);
	  return result;
	}

      return pseudo_from_raw_part (next_frame, pseudo_regnum,
				   ptype->raw_regnum, ptype->offset);

    case intelgt::XE_INVALID:
      break;
    }

  error (_("Unsupported device id 0x%" PRIx32), device_id);
}

/* Write the value of a pseudo-register REGNUM.  */

static void
intelgt_pseudo_register_write (gdbarch *arch,
			       const frame_info_ptr &next_frame,
			       int pseudo_regnum,
			       gdb::array_view<const gdb_byte> buf)
{
  intelgt_pseudo_register *ptype
    = intelgt_find_pseudo_register_by_number (arch, pseudo_regnum);

  if (ptype->read_only)
    error (_("Pseudo-register %d is read-only"), pseudo_regnum);

  gdb_assert (ptype->raw_regnum != -1);
  int raw_size = register_size (arch, ptype->raw_regnum);

  uint32_t device_id = get_device_id (current_inferior ());
  intelgt::xe_version device_version = intelgt::get_xe_version (device_id);

  switch (device_version)
    {
    case intelgt::XE_HP:
    case intelgt::XE_HPG:
    case intelgt::XE_HPC:
    case intelgt::XE2:
    case intelgt::XE3:
      {
	int reg_size = register_size (arch, pseudo_regnum);
	gdb_assert (reg_size + ptype->offset <= raw_size);
	pseudo_to_raw_part (next_frame, buf, ptype->raw_regnum, ptype->offset);
	return;
      }

    case intelgt::XE3P_XPC:
      if (ptype->name == "ip")
	{
	  /* IP register has a variable size based on the heap mode.  Thus it
	     needs to be handled differently.  Instruction pointer is stored
	     in CR0.2 in heapful mode, and in CR0.{2,3} in heapless mode
	     (64-bit address). CR0 elements are 4 bytes wide.  */
	  regcache *regcache = get_thread_regcache (inferior_thread ());
	  size_t ip_size = (is_heapless (regcache) ? 2 * sizeof (uint32_t)
						       : sizeof (uint32_t));
	  std::string error_msg = _("Cannot write to IP register.");
	  if (ptype->offset + ip_size > raw_size)
	    error (_("Cannot write to IP register: "
		     "Unexpected 'cr0' register size: %d bytes."), raw_size);
	  gdb::byte_vector raw_buf_part (ip_size, 0);
	  memcpy (raw_buf_part.data (), buf.data (), ip_size);
	  put_frame_register_bytes
	    (next_frame, ptype->raw_regnum, ptype->offset,
	     gdb::make_array_view (raw_buf_part.data (), ip_size));
	  return;
	}

      pseudo_to_raw_part (next_frame, buf, ptype->raw_regnum, ptype->offset);
      return;

    case intelgt::XE_INVALID:
      break;
    }

  error (_("Unsupported device id 0x%" PRIx32), device_id);
}

/* Called by tdesc_use_registers each time a new regnum
   is assigned.  Used to track down assigned numbers for
   any important regnums.  */

static int
intelgt_unknown_register_cb (gdbarch *arch, tdesc_feature *feature,
			     const char *reg_name, int possible_regnum)
{
  intelgt_gdbarch_data *data = get_intelgt_gdbarch_data (arch);

  /* First, check if this a beginning of a not yet tracked regset
     assignment.  */

  for (int regset = 0; regset < intelgt::regset_count; ++regset)
    {
      if (data->regset_ranges[regset].start == -1
	  && feature->name == intelgt::dwarf_regset_features[regset])
	{
	  data->regset_ranges[regset].start = possible_regnum;
	  data->regset_ranges[regset].end
	      = feature->registers.size () + possible_regnum;
	  break;
	}
    }

  /* Second, check if it is any specific individual register that
     needs to be tracked.  */
  if (strcmp ("r0", reg_name) == 0)
    data->r0_regnum = possible_regnum;
  else if (strcmp ("r26", reg_name) == 0)
    data->retval_regnum = possible_regnum;
  else if (strcmp ("cr0", reg_name) == 0)
    data->cr0_regnum = possible_regnum;
  else if (strcmp ("sr0", reg_name) == 0)
    data->sr0_regnum = possible_regnum;
  else if (strcmp ("isabase", reg_name) == 0)
    data->isabase_regnum = possible_regnum;
  else if (strcmp ("ce", reg_name) == 0)
    data->ce_regnum = possible_regnum;
  else if (strcmp ("genstbase", reg_name) == 0)
    data->genstbase_regnum = possible_regnum;
  else if (strcmp ("dbg0", reg_name) == 0)
    data->dbg0_regnum = possible_regnum;
  else if (strcmp ("fc0", reg_name) == 0)
    data->fc0_regnum = possible_regnum;
  else if (strcmp ("fc1", reg_name) == 0)
    data->fc1_regnum = possible_regnum;
  else if (strcmp ("dbgscrbase", reg_name) == 0)
    data->dbgscrbase_regnum = possible_regnum;
  else if (strcmp ("dbgscrsize", reg_name) == 0)
    data->dbgscrsize_regnum = possible_regnum;
  else if (strcmp ("mf0", reg_name) == 0)
    data->mf0_regnum = possible_regnum;

  return possible_regnum;
}

/* Implement the 'register_reggroup_p' gdbarch method.  */

static int
intelgt_register_reggroup_p (gdbarch *gdbarch, int regnum,
			     const reggroup *group)
{
  /* Enable saving of all registers during inferior calls.  */
  if (group == save_reggroup)
    return 1;

  /* Enable printing of the GRF vector registers with the 'info registers'
     command.  */
  if (group == general_reggroup)
    {
      intelgt_gdbarch_data *data = get_intelgt_gdbarch_data (gdbarch);

      if (data->regset_ranges[intelgt::regset_grf].start != -1
	  && data->regset_ranges[intelgt::regset_grf].start <= regnum
	  && regnum < data->regset_ranges[intelgt::regset_grf].end)
	return 1;
    }

  int ret = tdesc_register_in_reggroup_p (gdbarch, regnum, group);
  if (ret != -1)
    return ret;

  return default_register_reggroup_p (gdbarch, regnum, group);
}

/* Build the NT_PRPSINFO for IntelGT.  */

static char *
intelgt_make_prpsinfo (bfd *obfd, char *obuf, int *obufsize,
		       const char *fname, const char *xml)
{
  /* The note data should be in the following format <FNAME 0x0 XML 0x0>.  */
  int fname_len = strlen (fname);
  int xml_len = strlen (xml);
  gdb::byte_vector data (fname_len + xml_len + 2, 0);
  memcpy (data.data (), fname, fname_len);
  memcpy (data.data () + fname_len + 1, xml, xml_len);
  return elfcore_write_note (obfd, obuf, obufsize, "CORE", NT_PRPSINFO,
			     data.data (), data.size ());
}

/* Build the NT_PRSTATUS for IntelGT.  */

static char *
intelgt_make_prstatus (bfd *obfd, char *obuf, int *obufsize, uint64_t tid,
		       uint32_t signal, uint32_t slm, const char *regs,
		       int regs_size)
{
  int note_len = 8 + 4 + 4 + regs_size;
  gdb::byte_vector data (note_len, 0);
  bfd_put_64 (obfd, tid, data.data ());
  bfd_put_32 (obfd, signal, data.data () + 8);
  bfd_put_32 (obfd, slm, data.data () + 12);
  memcpy (data.data () + 16, regs, regs_size);
  return elfcore_write_note (obfd, obuf, obufsize, "CORE", NT_PRSTATUS,
			     data.data (), data.size ());
}

/* Implement the "iterate_over_regset_sections" gdbarch method.
   This is used for both writing regsets to a core file and
   later reading it back in GDB.  */

static void
intelgt_iterate_over_regset_sections (struct gdbarch *gdbarch,
				      iterate_over_regset_sections_cb *cb,
				      void *cb_data,
				      const struct regcache *regcache)
{
  /* Generate register maps from the target description.  There may
     be a more elegant way to automatically supply/collect all known
     registers directly from a regcache but at the moment of implementing
     this it was not found.  */
  std::vector<struct regcache_map_entry> intelgt_regmap;
  int count = gdbarch_num_regs (gdbarch);
  int total_size = 0;

  /* Supply/collect all known features using a single ".reg" section.
     Content is fully dynamic and based on the target description
     embedded in the core file itself, thus there is no need to
     distinguish different register groups here.  */
  for (int reg = 0; reg < count; ++reg)
    {
      int size = register_size (gdbarch, reg);
      total_size += size;
      intelgt_regmap.push_back ({ 1, reg, size });
    }

  intelgt_regmap.push_back ({ 0, 0, 0 });

  struct regset intelgt_regset
      = { intelgt_regmap.data (), regcache_supply_regset,
	  regcache_collect_regset };

  cb (".reg", total_size, total_size, &intelgt_regset, NULL, cb_data);
}

/* Structure for passing information from
   intelgt_collect_thread_registers via an iterator to
   intelgt_collect_regset_section_cb.  */

struct intelgt_collect_regset_section_cb_data
{
  const struct regcache *regcache;
  bfd *obfd;
  char *note_data;
  int *note_size;
  unsigned long lwp;
  enum gdb_signal stop_signal;
  int abort_iteration;
};

/* Writes an ELF note with a register values for a single
   GDB section.  Right now we put all registers into a single
   ".reg" pseudo-section so this is expected to be called
   only once.  */

static void
intelgt_collect_regset_section_cb (const char *sect_name, int supply_size,
				   int collect_size,
				   const struct regset *regset,
				   const char *human_name, void *cb_data)
{
  struct intelgt_collect_regset_section_cb_data *data
    = (struct intelgt_collect_regset_section_cb_data *) cb_data;

  if (data->abort_iteration)
    return;

  gdb_assert (regset->collect_regset);

  char *buf = (char *) xmalloc (collect_size);
  regset->collect_regset (regset, data->regcache, -1, buf, collect_size);

  gdb_assert (strcmp (sect_name, ".reg") == 0);
  data->note_data = (char *) intelgt_make_prstatus (
      data->obfd, data->note_data, data->note_size, data->lwp,
      gdb_signal_to_host (data->stop_signal), 0 /* slm */, buf, collect_size);

  xfree (buf);

  if (data->note_data == NULL)
    data->abort_iteration = 1;
}

/* Records the thread's register state for the corefile note
   section.  */

static char *
intelgt_collect_thread_registers (const struct regcache *regcache,
				  ptid_t ptid, bfd *obfd,
				  char *note_data, int *note_size,
				  enum gdb_signal stop_signal)
{
  struct gdbarch *gdbarch = regcache->arch ();
  struct intelgt_collect_regset_section_cb_data data;

  data.regcache = regcache;
  data.obfd = obfd;
  data.note_data = note_data;
  data.note_size = note_size;
  data.stop_signal = stop_signal;
  data.abort_iteration = 0;
  data.lwp = ptid.lwp ();

  gdbarch_iterate_over_regset_sections (gdbarch,
					intelgt_collect_regset_section_cb,
					&data, regcache);
  return data.note_data;
}

/* Arguments used by `intelgt_corefile_write_thread`.  Some of them
   (primarily note_data/note_size) will be updated during the
   iteration and later used by the caller.  */

struct intelgt_corefile_thread_data
{
  struct gdbarch *gdbarch;
  bfd *obfd;
  char *note_data;
  int *note_size;
  enum gdb_signal stop_signal;
};

/* Writes ELF note data for a single thread.  Does so by collecting all
   registers from the regcache and packing those into a buffer according to a
   regmap.  */

static void
intelgt_corefile_write_thread (struct thread_info *info,
			       struct intelgt_corefile_thread_data *args)
{
  struct regcache *regcache;
  regcache = get_thread_arch_regcache (info->inf, info->ptid,
				       args->gdbarch);

  target_fetch_registers (regcache, -1);

  args->note_data = intelgt_collect_thread_registers (
      regcache, info->ptid, args->obfd, args->note_data, args->note_size,
      args->stop_signal);
}

/* Build the note section for a corefile, and return it in a malloc buffer.  */

__attribute__((unused)) /* See FIXME in intelgt_gdbarch_init funciton.  */
static gdb::unique_xmalloc_ptr<char>
intelgt_make_corefile_notes (struct gdbarch *gdbarch, bfd *obfd,
			     int *note_size)
{
  gdb::unique_xmalloc_ptr<char> note_data;
  const char *xml = tdesc_get_features_xml (gdbarch_target_desc (gdbarch));
  note_data.reset (intelgt_make_prpsinfo (obfd, note_data.release (),
					  note_size, "GPU", xml + 1));
  try
    {
      update_thread_list ();
    }
  catch (const gdb_exception_error &e)
    {
      exception_print (gdb_stderr, e);
      return note_data;
    }

  struct intelgt_corefile_thread_data thread_args;
  thread_args.gdbarch = gdbarch;
  thread_args.obfd = obfd;
  thread_args.note_data = note_data.release ();
  thread_args.note_size = note_size;
  /* In case of `gcore` there is no signal: */
  thread_args.stop_signal = GDB_SIGNAL_0;

  for (thread_info *thread : current_inferior ()->threads ())
    intelgt_corefile_write_thread (thread, &thread_args);

  /* File (compute kernel) mappings.  */
  type_allocator alloc (gdbarch);
  struct type *long_type
    = init_integer_type (alloc, gdbarch_long_bit (gdbarch), 0, "long");
  file_mappings_builder mapping_builder (long_type);

  uint64_t count = 0;

  for (solib &so : current_program_space->solibs ())
    {
      if (so.name == "")
	continue;
      ++count;
      ULONGEST so_addr = count << 50;

      /* Find the kernel ELF on the local filesystem and copy it
	into the core file memory: */

      void *content = nullptr;
      ULONGEST so_size = 0;
      if (so.begin != 0 && so.end != 0)
	{
	  gdb_assert (so.end > so.begin);
	  so_size = so.end - so.begin;
	  content = xmalloc (so_size);
	  read_memory (so.begin, (gdb_byte *) content, so_size);
	}
      else
	{
	  FILE *so_file = fopen (so.name.c_str (), "r");
	  if (so_file == nullptr)
	    error ("Could not open the file %s", so.name.c_str ());
	  fseek (so_file, 0L, SEEK_END);
	  so_size = ftell (so_file);
	  gdb_assert (so_size > 0);
	  fseek (so_file, 0, SEEK_SET);
	  content = xmalloc (so_size);
	  ULONGEST rsize = fread (content, 1, so_size, so_file);
	  fclose (so_file);
	  if (rsize != so_size)
	    error ("Failed to read %s", so.name.c_str ());
	}

      flagword flags = SEC_ALLOC | SEC_HAS_CONTENTS | SEC_LOAD;
      asection *osec = bfd_make_section_anyway_with_flags (obfd,
							   "load-bin-gt",
							   flags);
      if (osec == nullptr)
       {
	 error ("Failed to create a section: %s",
		bfd_errmsg (bfd_get_error ()));
	 continue;
       }
      bfd_set_section_size (osec, so_size);
      bfd_set_section_vma (osec, so_addr);
      bfd_set_section_lma (osec, 0);
      if (!bfd_set_section_userdata (osec, content))
	error ("Failed to set section contents: %s",
	       bfd_errmsg (bfd_get_error ()));

      mapping_builder.add ({so_addr, so_size, so.addr_low,
			    so.name.c_str ()});
    }

  gdb::byte_vector file_note_data = mapping_builder.build ();
  thread_args.note_data = elfcore_write_file_note (obfd,
						   thread_args.note_data,
						   thread_args.note_size,
						   file_note_data.data (),
						   file_note_data.size ());

  note_data.reset (thread_args.note_data);
  return note_data;
}

static int
intelgt_core_load_hook (struct gdbarch *gdbarch, bfd *abfd)
{
  asection *section = bfd_get_section_by_name (abfd, ".note.linuxcore.file");
  if (section == nullptr)
    return -1;

  type_allocator alloc (gdbarch);
  type *long_type
      = init_integer_type (alloc, gdbarch_long_bit (gdbarch), 0, "long");

  size_t note_size = bfd_section_size (section);
  gdb::def_vector<gdb_byte> contents (note_size);
  if (!bfd_get_section_contents (current_program_space->core_bfd (),
				 section, contents.data (), 0,
				 note_size))
    {
      warning (_("could not get core note contents"));
      return -1;
    }

  iterate_file_mappings (
      &contents, long_type, abfd,
      [=] (int count)
       {
       },
      [=] (int i, const bfd_build_id *build_id, const file_mapping &fm)
       {
	 gdb_bfd_ref_ptr mem_bfd (gdb_bfd_open_from_target_memory (
	       fm.vaddr, fm.size, "elf64-intelgt"));
	 gdb_printf (_("Loading object file embedded into "
			    "the core at 0x%lx-0x%lx\n"),
	       fm.vaddr, fm.vaddr + fm.size);
	 if (!bfd_check_format (mem_bfd.get (), bfd_object))
	   error (_("Got object file from the core but "
		    "can't read symbols: %s."),
		  bfd_errmsg (bfd_get_error ()));

	 section_addr_info sai;
	 bfd_section *sec;
	 for (sec = mem_bfd->sections; sec != NULL; sec = sec->next)
	   if ((bfd_section_flags (sec) & (SEC_ALLOC | SEC_LOAD)) != 0)
	     sai.emplace_back (bfd_section_vma (sec) + fm.offset,
			       bfd_section_name (sec), sec->index);

	 objfile *objf = symbol_file_add_from_bfd (mem_bfd, fm.filename,
						   0, &sai,
						   OBJF_SHARED, NULL);
	 current_program_space->add_target_sections (objf);
	 reinit_frame_cache ();
       });

  return 0;
}

/* Core file may contain pid values in different formats, depending on a setup.
   Check which one is available and adapt text representation accordingly.  */

static std::string
intelgt_core_pid_to_str (struct gdbarch *gdbarch, ptid_t ptid)
{
  if (ptid.lwp () != 0)
    return string_printf ("LWP %ld", ptid.lwp ());
  else
    return normal_pid_to_str (ptid);
}

/* Core file may embed a target description information about registers
   used during the crashed program execution.  Use it if present.  */

static const struct target_desc *
intelgt_core_read_description (struct gdbarch *gdbarch,
			       struct target_ops *target, bfd *abfd)
{
  asection *section = bfd_get_section_by_name (abfd, ".note.intelgt");
   if (section == nullptr)
    return nullptr;
  size_t note_size = bfd_section_size (section);
  gdb::def_vector<char> contents (note_size, 0);
  if (!bfd_get_section_contents (abfd, section, contents.data (), 0,
				 note_size))
    return nullptr;
  gdb_assert (contents.back () == 0);
  /* Skip fname.  */
  size_t fname_len = strlen (contents.data ()) + 1;
  auto tdesc = string_read_description_xml (contents.data () + fname_len);
  if (tdesc == nullptr)
    error ("Can't handle intelgt core file with a missing target description");
  return tdesc;
}

/* Filter VMAs to be dumped to a core file.  Currently nothing
   is written - .text will come from an embedded full binary and
   there is no good way to get small enough useful set of user pages
   to keep.  Core files generated by the system will have more
   memory regions though.  */

static int
intelgt_find_memory_regions (struct gdbarch *gdbarch,
			     find_memory_region_ftype func, void *obfd)
{
  return 0;
}

/* Check if a small struct can be promoted.  Struct arguments less than or
   equal to 128-bits and only containing primitive element types are passed by
   value as a vector of bytes, and are stored in the SoA (structure of arrays)
   format on GRFs.  Similarly for struct return values less than or equal
   to 64-bits and containing only primitive element types.  */

static bool
is_a_promotable_small_struct (type *arg_type, int max_size)
{
  if (!class_or_union_p (arg_type))
    return false;

  /* The struct is not promoted if it is larger than MAX_SIZE.  */
  if (arg_type->length () > max_size)
    return false;

  int n_fields = arg_type->num_fields ();
  for (int field_idx = 0; field_idx < n_fields; ++field_idx)
    {
      type *field_type = check_typedef (arg_type->field (field_idx).type ());

      if (field_type->code () != TYPE_CODE_INT
	  && field_type->code () != TYPE_CODE_BOOL
	  && field_type->code () != TYPE_CODE_ENUM
	  && field_type->code () != TYPE_CODE_FLT
	  && field_type->code () != TYPE_CODE_PTR)
	return false;
    }

  return true;
}

/* Return the total memory, in bytes, used to store a field within a struct,
   which is the sum of the actual size of the field and the added padding.
   The padding could be between fields (intra-padding) or at the end of the
   struct (inter-padding).  */

static unsigned int
get_field_total_memory (type *struct_type, int field_index)
{
  gdb::array_view<field> fields = struct_type->fields ();
  type *field_type = check_typedef (struct_type->field (field_index).type ());
  int field_len = field_type->length ();
  int current_pos = fields[field_index].loc_bitpos () / 8;

  /* Determine the memory occupation of the field (field size + padding).  */
  unsigned int total_memory = field_len;
  if (field_index < struct_type->num_fields () - 1)
    {
      int next_pos = fields[field_index + 1].loc_bitpos () / 8;
      total_memory = next_pos - current_pos;
    }
  else
    total_memory = (struct_type->length () - current_pos);

  return total_memory;
}

/* Return the number of registers required to store an argument.  ARG_TYPE is
   the type of the argument.  */

static unsigned int
get_argument_required_registers (gdbarch *gdbarch, type *arg_type)
{
  const int len = arg_type->length ();
  const unsigned int simd_width = inferior_thread ()->get_simd_width ();
  const int address_size_byte = gdbarch_addr_bit (gdbarch) / 8;
  /* We need to know the size of a GRF register.  The retval register is a GRF,
     so just use its size.  */
  const int intelgt_register_size = register_size (
    gdbarch, get_intelgt_gdbarch_data (gdbarch)->retval_regnum);
  unsigned int required_registers = 1;

  /* Compute the total required memory.  */
  unsigned int required_memory = 0;
  if (class_or_union_p (arg_type)
      && !(is_a_promotable_small_struct (arg_type,
					 PROMOTABLE_STRUCT_MAX_SIZE)))
    required_memory = simd_width * address_size_byte;
  else
    required_memory = simd_width * len;

  /* Compute the number of the required registers to store the variable.  */
  required_registers = required_memory / intelgt_register_size;
  if (required_memory % intelgt_register_size != 0)
    required_registers++;

  return required_registers;
}

/* Intelgt implementation of the "value_arg_coerce" method.  */

static value *
intelgt_value_arg_coerce (gdbarch *gdbarch, value *arg,
			  type *param_type, int is_prototyped)
{
  /* Intelgt target accepts arguments less than the width of an
     integer (32-bits).  No need to do anything.  */

  type *arg_type = check_typedef (arg->type ());
  type *type = param_type ? check_typedef (param_type) : arg_type;

  return value_cast (type, arg);
}

/* Intelgt implementation of the "dummy_id" method.  */

static struct frame_id
intelgt_dummy_id (struct gdbarch *gdbarch, const frame_info_ptr &this_frame)
{
  /* Extract the front-end frame pointer from the 'framedesc' register.  */
  intelgt_gdbarch_data *data = get_intelgt_gdbarch_data (gdbarch);
  int framedesc_regnum = data->framedesc_base_regnum ();
  bfd_endian byte_order = gdbarch_byte_order (gdbarch);

  gdb_assert (register_size (gdbarch, framedesc_regnum) <= 64);
  gdb_byte buf[64];
  get_frame_register (this_frame, framedesc_regnum, buf);
  regcache *regcache = get_thread_regcache (inferior_thread ());
  struct_elt elt
    = lookup_struct_elt (data->get_framedesc_type (regcache), "fe_fp", 0);
  CORE_ADDR fe_fp = extract_unsigned_integer (buf + elt.offset / 8,
					      elt.field->type ()->length (),
					      byte_order);

  return frame_id_build (fe_fp, get_frame_pc (this_frame));
}

/* Intelgt implementation of the "return_in_first_hidden_param_p" method.  */

static int
intelgt_return_in_first_hidden_param_p (gdbarch *gdbarch, type *type)
{
  /* Non-promotable structure return values are converted
     to be passed by reference as the first argument in the arguments
     list of the function.  */
  return (
    class_or_union_p (type)
    && !is_a_promotable_small_struct (type, PROMOTABLE_STRUCT_MAX_SIZE));
}

/* Adjust the address upwards (direction of stack growth) so that the stack is
   always aligned.  According to the spec, the FE stack should be
   OWORD aligned.  */

static CORE_ADDR
intelgt_frame_align (struct gdbarch *gdbarch, CORE_ADDR addr)
{
  return align_up (addr, OWORD_SIZE);
}

/* Intelgt implementation of the "unwind_sp" method.  The FE_SP
   is being considered.  */

static CORE_ADDR
intelgt_unwind_sp (gdbarch *gdbarch, const frame_info_ptr &next_frame)
{
  /* Extract the front-end stack pointer from the 'framedesc' register.  */
  intelgt_gdbarch_data *data = get_intelgt_gdbarch_data (gdbarch);
  int framedesc_regnum = data->framedesc_base_regnum ();
  value *unwound_framedesc
    = frame_unwind_register_value (next_frame, framedesc_regnum);
  gdb_byte *raw_bytes = unwound_framedesc->contents_raw ().data ();
  bfd_endian byte_order = gdbarch_byte_order (gdbarch);
  regcache *regcache = get_thread_regcache (inferior_thread ());
  struct_elt elt
    = lookup_struct_elt (data->get_framedesc_type (regcache), "fe_sp", 0);
  CORE_ADDR fe_sp
    = extract_unsigned_integer (raw_bytes + (elt.offset / 8),
				elt.field->type ()->length (), byte_order);
  return fe_sp;
}

/* Read the debug area info and initialize SCRATCH_AREA in intelgt data.  */

static void
intelgt_init_scratch_area (gdbarch *gdbarch)
{
  CORE_ADDR start = 0ull, end = 0ull;
  intelgt_gdbarch_data *data = get_intelgt_gdbarch_data (gdbarch);
  regcache *regcache = get_thread_regcache (inferior_thread ());

  /* Check if the DEBUG_SCRATCH registers are available, in such case,
     DBGSCRBASE points to the start address of the debug scratch area, and
     DBGSCRSIZE indicates its size in bytes.  */
  if (data->dbgscrbase_regnum != -1 && data->dbgscrsize_regnum != -1)
    {
      std::string error_msg = _("Cannot determine debuger scratch area.");
      uint64_t dbgscrbase;
      intelgt_read_register_part (regcache, data->dbgscrbase_regnum, 0,
				  sizeof (uint64_t), (gdb_byte *) &dbgscrbase,
				  error_msg.c_str ());
      start = (CORE_ADDR) dbgscrbase;
      uint64_t dbgscrsize;
      intelgt_read_register_part (regcache, data->dbgscrsize_regnum, 0,
				  sizeof (uint64_t), (gdb_byte *) &dbgscrsize,
				  error_msg.c_str ());
      end = (CORE_ADDR) dbgscrsize + start;
    }
  else
    {
      /* We need to read the debug area header to determine the boundaries.  */

      if (data->dbgscrbase_regnum != -1 || data->dbgscrsize_regnum != -1)
	dprintf ("Debugger registers are partially available.\n"
		 "dbgscrbase regnum: %d, dbgscrsize regnum: %d.",
		 data->dbgscrbase_regnum, data->dbgscrsize_regnum);

      /* Layout of the debug area header.  */
      struct debug_area_header
      {
	char magic[8] = "";
	uint64_t reserved_1 = 0;
	uint8_t version = 0;
	uint8_t pgsize = 0;
	uint8_t size = 0;
	uint8_t reserved_2 = 0;
	uint16_t scratch_begin = 0;
	uint16_t scratch_end = 0;
      } dbg_header;

      CORE_ADDR isabase = intelgt_get_isabase (regcache);
      int err = target_read_memory (isabase, (gdb_byte *)&dbg_header,
				    sizeof dbg_header);
      if (err != 0)
	error (_("Target failed to read the debug area header at %s"),
	       paddress (gdbarch, isabase));

      if (strcmp (dbg_header.magic, "dbgarea") != 0)
	error (_("Failed to find scratch debug area at %s"),
	       paddress (gdbarch, isabase));

      if (dbg_header.version != 0)
	error (_("Unknown version of debug area header."));
      start = isabase + dbg_header.scratch_begin;
      end = isabase + dbg_header.scratch_end;
    }

  if (end < start)
    error (_("Incorrect boundaries of scratch area: start %s, end %s"),
	   paddress (gdbarch, start), paddress (gdbarch, end));

  /* Initialize SCRATCH_AREA.  */
  data->scratch_area = new target_memory_allocator (start, end - start);
}

/* Return a pointer to the scratch area object.  */

static target_memory_allocator *
get_scratch_area (gdbarch *gdbarch)
{
  intelgt_gdbarch_data *data = get_intelgt_gdbarch_data (gdbarch);
  if (data->scratch_area == nullptr)
    {
      intelgt_init_scratch_area (gdbarch);
      if (data->scratch_area == nullptr)
	error (_("Device scratch area is needed for this operation but could "
		 "not be found."));
    }

  return data->scratch_area;
}

/* Create dummy ret instruction on the buffer provided as a first argument.
   The instruction buffer BUFF needs to be filled with zeros.  */

static void
encode_ret (gdb_byte buff[], gdbarch *gdbarch, uint32_t device_id)
{
  intelgt::xe_version device_version = intelgt::get_xe_version (device_id);
  switch (device_version)
    {
    case intelgt::XE_HP:
    case intelgt::XE_HPG:
    case intelgt::XE_HPC:
    case intelgt::XE2:
    case intelgt::XE3:
    case intelgt::XE3P_XPC:
      {
	/* Assign ret opcode.  */
	buff[0] = 0x2d;

	intelgt_gdbarch_data *arch_data = get_intelgt_gdbarch_data (gdbarch);
	thread_info *tp = inferior_thread ();
	bool heapless = is_heapless (get_thread_regcache (tp));

	/* We are building r<framedesc-regnum>.<retip-subreg>, set RegFile to
	   GRF, and use sub-register 4 in heapless mode, and 0 in heapful
	   mode.  */
	buff[8] = (heapless ? 0x44 : 0x04);
	/* Src0RegNum for the RET instruction.  */
	uint32_t src0_reg
	  = arch_data->framedesc_base_regnum ()
	    - arch_data->regset_ranges[intelgt::regset_grf].start;
	buff[9] = (src0_reg & 0xff);
	/* Bit 8 of the 9-bit Src0RegNum field to address 512 GRFs.  */
	buff[5] |= (((src0_reg >> 8) & 0x1) == 0x1) ? 0x20 : 0;

	const uint32_t simd_width = tp->get_simd_width ();
	gdb_byte exec_size = 0;
	while ((simd_width >> exec_size) > 1)
	  exec_size++;
	/* Make sure that 2^EXEC_SIZE = SIMD_WIDTH.  */
	gdb_assert (1 << exec_size == simd_width);

	switch (device_version)
	  {
	  case intelgt::XE_HP:
	  case intelgt::XE_HPG:
	    buff[2] = exec_size;
	    break;

	  case intelgt::XE_HPC:
	  case intelgt::XE2:
	  case intelgt::XE3:
	  case intelgt::XE3P_XPC:
	    buff[2] = exec_size << 2;
	    break;

	  default:
	    gdb_assert_not_reached ("Unexpected device id 0x%" PRIx32,
				    device_id);
	  }
	return;
      }

    case intelgt::XE_INVALID:
      break;
    }
  error (_("Unsupported device id 0x%" PRIx32), device_id);
}

/* Make the current thread execute a dummy RET instruction.  */

static void
intelgt_run_ret_inst (gdbarch *gdbarch)
{
  dprintf ("Running a dummy RET instruction.");

  target_memory_allocator *scratch_area = get_scratch_area (gdbarch);
  CORE_ADDR ret_inst_addr = scratch_area->alloc (intelgt::MAX_INST_LENGTH);
  SCOPE_EXIT { scratch_area->free (ret_inst_addr); };

  type *void_type
    = type_allocator (gdbarch).new_type (TYPE_CODE_VOID,
					 gdbarch_addr_bit (gdbarch),
					 "dummy_ret");
  type *func_void_type = make_function_type (void_type, nullptr);
  value *val = value::allocate (func_void_type);
  val->force_lval (ret_inst_addr);

  std::array<gdb_byte, intelgt::MAX_INST_LENGTH> buff {};

  uint32_t device_id = get_device_id (current_inferior ());
  gdb_byte *ret_inst = buff.data ();

  encode_ret (ret_inst, gdbarch, device_id);

  /* Inject the dummy RET instruction in the reserved space.  */
  if (target_write_memory (ret_inst_addr, buff.data (), buff.size ()) != 0)
    error (_("Target failed to inject a dummy RET instruction at %s"),
	   paddress (gdbarch, ret_inst_addr));

  /* Everything is ready to make the thread run the RET instruction.  In
     'intelgt_push_dummy_code', we are handling the DUMMY_RET differently from
     the regular inferior call flow, so that we don't inject an additional
     CALLA instruction.  */
  call_function_by_hand (val, nullptr, {});
}

struct intelgt_infcall_cleanup
{
  /* Current gdb architecture.  */
  gdbarch *arch;

  /* Address of the injected CALLA instruction.  */
  CORE_ADDR calla_addr;

  /* Value of CE register before starting the infcall.  */
  uint32_t prev_ce;
};

/* Intelgt implementation of the dummy frame dtor.  This function will be
   called when a dummy frame is removed or an error is thrown during the
   infcall flow.

   In this dtor, we free up the scratch memory that we used to inject the
   CALLA instruction in "intelgt_push_dummy_code".  */

static void
intelgt_infcall_dummy_dtor (void *data, int unused)
{
  /* Do not error out if any exception is thrown.  */
  try
    {
      auto infcall_cleanup_data = (intelgt_infcall_cleanup *) data;
      gdbarch *gdbarch = infcall_cleanup_data->arch;
      CORE_ADDR calla_addr = infcall_cleanup_data->calla_addr;
      uint32_t return_mask = infcall_cleanup_data->prev_ce;
      delete infcall_cleanup_data;

      target_memory_allocator *scratch_area = get_scratch_area (gdbarch);
      SCOPE_EXIT { scratch_area->free (calla_addr); };

      /* Here we execute a RET instruction to fix the running flow in case
	 of failures.  TODO Once we have a writable FC register, we no longer
	 need to run a dummy RET.  Instead, we simply update the "Call Mask"
	 and/or the "Channel Enables" fields.  */
      if (stopped_by_random_signal)
	{
	  /* Prepare the framedesc for the RET instruction.  */
	  thread_info *curr_thread = inferior_thread ();
	  regcache *regcache = get_thread_regcache (curr_thread);
	  intelgt_gdbarch_data *arch_data = get_intelgt_gdbarch_data (gdbarch);
	  const int framedesc_regnum = arch_data->framedesc_base_regnum ();

	  /* Update the RETURN_IP to reuse the same NOP breakpoint address.
	     See 'intelgt_push_dummy_code' for mode details on the
	     injected instructions.  */
	  CORE_ADDR bp_addr = calla_addr + intelgt::MAX_INST_LENGTH;
	  uint64_t return_ip = is_heapless (regcache)
			       ? bp_addr
			       : bp_addr - intelgt_get_isabase (regcache);
	  struct_elt elt
	    = lookup_struct_elt (arch_data->get_framedesc_type (regcache),
				 "return_ip", 0);
	  intelgt_write_register_part (regcache, framedesc_regnum,
				       elt.offset / 8,
				       elt.field->type ()->length (),
				       (gdb_byte *) &return_ip,
				       _("Cannot write return_ip."));

	  elt = lookup_struct_elt (arch_data->get_framedesc_type (regcache),
				   "return_callmask", 0);
	  /* Update the RETURN_MASK to reflect the caller CE.  */
	  intelgt_write_register_part (regcache, framedesc_regnum,
				       elt.offset / 8,
				       elt.field->type ()->length (),
				       (gdb_byte *) &return_mask,
				       _("Cannot write return_mask."));

	  /* We are ready to let the RET instruction run.  */
	  intelgt_run_ret_inst (gdbarch);
	}
    }
  catch (const gdb_exception_error &e)
    {
      exception_print (gdb_stderr, e);
    }
}


/* Create dummy calla instruction on the buffer provided as a first argument.
   The instruction buffer BUFF needs to be filled with zeros.  */

static void
encode_calla (gdb_byte buff[], CORE_ADDR funaddr, regcache *regcache,
	      uint32_t device_id)
{
  intelgt::xe_version device_version = intelgt::get_xe_version (device_id);
  switch (device_version)
    {
    case intelgt::XE_HP:
    case intelgt::XE_HPG:
    case intelgt::XE_HPC:
    case intelgt::XE2:
    case intelgt::XE3:
    case intelgt::XE3P_XPC:
      {
	/* Assign calla opcode.  */
	buff[0] = 0x2b;

	thread_info *current_thread = inferior_thread ();
	bool heapless = is_heapless (regcache);
	int predication_bit = 0;

	/* Compute the execution size from SIMD_WIDTH, below is the EXEC_SIZE
	   encoding according to the spec.
	   000b = 1 Channels
	   001b = 2 Channels
	   010b = 4 Channels
	   011b = 8 Channels
	   100b = 16 Channels
	   101b = 32 Channels.  */
	const uint32_t simd_width = get_simd_width_for_pc (funaddr);
	uint32_t exec_size = 0;
	while ((simd_width >> exec_size) > 1)
	  exec_size++;

	/* Make sure that 2^EXEC_SIZE = SIMD_WIDTH.  */
	gdb_assert (1 << exec_size == simd_width);

	switch (device_version)
	  {
	  case intelgt::XE_HP:
	  case intelgt::XE_HPG:
	    predication_bit = 24;
	    buff[2] = exec_size;
	    break;

	  case intelgt::XE_HPC:
	  case intelgt::XE2:
	  case intelgt::XE3:
	  case intelgt::XE3P_XPC:
	    predication_bit = 26;
	    buff[2] = exec_size << 2;
	    break;

	  default:
	    gdb_assert_not_reached ("Unexpected device id 0x%" PRIx32,
				    device_id);
	  }

	gdbarch *arch = regcache->arch ();
	intelgt_gdbarch_data *data = get_intelgt_gdbarch_data (arch);

	/* Enable predication to run the inferior call with a single lane.  */
	if (current_thread->has_simd_lanes ())
	  {
	    /* Enable $F0 predication.  */
	    intelgt::set_inst_bit (buff, predication_bit);

	    /* Update the predication flag register $F0 using the current
	       lane.  */
	    const int current_lane = current_thread->current_simd_lane ();
	    if (!current_thread->is_simd_lane_active (current_lane))
	      error (_("Cannot run inferior calls for inactive lanes: lane %d"),
		     current_lane);

	    const int f0_regnum
	      = data->regset_ranges[intelgt::regset_flag].start;
	    if (f0_regnum == -1)
	      error (_("F0 register is needed for this operation but could "
		       "not be found."));

	    gdb_assert (0 <= current_lane && current_lane < 32);
	    ULONGEST f0 = 1ul << current_lane;
	    regcache->cooked_write (f0_regnum, f0);
	  }

	/* We are building r<framedesc-regnum>.<retip-subreg>, set RegFile to
	   GRF, and use sub-register 4 in heapless mode, and 0 in heapful
	   mode.  */
	buff[6] = (heapless ? 0x44 : 0x04);
	/* Destination register number for the CALLA instruction.  The
	   instruction fields use GRF-relative numbering, whereas
	   'framedesc_base_regnum' returns a GDB regnum.  */
	uint32_t grf_base = data->regset_ranges[intelgt::regset_grf].start;
	uint32_t dst_regnum = data->framedesc_base_regnum ();
	uint32_t dst_reg = dst_regnum - grf_base;
	buff[7] = (dst_reg & 0xff);
	/* Bit 8 of the 9-bit DstRegNum field to address 512 GRFs.  */
	buff[5] |= (((dst_reg >> 8) & 0x1) == 0x1) ? 0x10 : 0;

	/* Set the source register to be (framedesc-regnum - 1), we use this
	   register to store the JIP address.  */
	uint32_t src_regnum = dst_regnum - 1;
	uint32_t src_reg = src_regnum - grf_base;
	buff[8] = 0x4;
	buff[9] = (src_reg & 0xff);
	/* Bit 8 of the 9-bit Src0RegNum field to address 512 GRFs.  */
	buff[5] |= (((src_reg >> 8) & 0x1) == 0x1) ? 0x20 : 0;

	/* Determine the jump IP from function address.
	   In heapful mode: FUNADDR = JIP + $isabase
	   In heapless mode: FUNADDR = JIP.  */
	CORE_ADDR jump_ip
	  = (heapless ? funaddr : (funaddr - intelgt_get_isabase (regcache)));
	int ip_size = (heapless ? sizeof (uint64_t) : sizeof (uint32_t));

	/* Store the JIP in the source register.  */
	intelgt_write_register_part (regcache, src_regnum, 0,
				     ip_size,
				     (gdb_byte *) &jump_ip,
				     _("Cannot store jump IP."));
	return;
      }

    case intelgt::XE_INVALID:
      break;
    }
  error (_("Unsupported device id 0x%" PRIx32), device_id);
}


/* Create dummy nop instruction on the buffer provided as a first argument.
   The instruction buffer BUFF needs to be filled with zeros.  */

static void
encode_nop (gdb_byte buff[], uint16_t device_id)
{
  intelgt::xe_version device_version = intelgt::get_xe_version (device_id);
  switch (device_version)
    {
    case intelgt::XE_HP:
    case intelgt::XE_HPG:
    case intelgt::XE_HPC:
    case intelgt::XE2:
    case intelgt::XE3:
    case intelgt::XE3P_XPC:
      {
	/* Assign NOP opcode.  */
	buff[0] = 0x60;
	return;
      }

    case intelgt::XE_INVALID:
      break;
    }
  error (_("Unsupported device id 0x%" PRIx32), device_id);
}

/* Intelgt implementation of the "push_dummy_code" method.

   In this function, we are injecting a CALLA instruction in the debug area.
   We set the REAL_PC to start executing from the injected instruction,
   which will then force the function to return to the next address, and that
   would be the BP_ADDR.  */

static CORE_ADDR
intelgt_push_dummy_code (gdbarch *gdbarch, CORE_ADDR sp, CORE_ADDR funaddr,
			 value **args, int nargs, type *value_type,
			 CORE_ADDR *real_pc, CORE_ADDR *bp_addr,
			 regcache *regcache,
			 dummy_frame_dtor_ftype **arch_dummy_dtor,
			 void **dtor_data)
{
  intelgt_gdbarch_data *data = get_intelgt_gdbarch_data (gdbarch);
  target_memory_allocator *scratch_area = get_scratch_area (gdbarch);
  bool heapless = is_heapless (regcache);

  /* We are executing a dummy RET instruction to fix the running flow.
     Hence we do not need to inject a calla.  */
  if (value_type->name () && strcmp (value_type->name (), "dummy_ret") == 0)
    {
      /* Use the RETURN_IP as a breakpoint address for the dummy RET.  */
      const int framedesc_regnum = data->framedesc_base_regnum ();
      struct_elt elt
	= lookup_struct_elt (data->get_framedesc_type (regcache),
			     "return_ip", 0);
      uint64_t return_ip = 0x0;
      intelgt_read_register_part (regcache, framedesc_regnum,
				  elt.offset / 8,
				  elt.field->type ()->length (),
				  (gdb_byte *) &return_ip,
				  _("Cannot read return_ip from framedesc."));
      *real_pc = funaddr;
      *bp_addr
	= heapless ? return_ip : (return_ip + intelgt_get_isabase (regcache));
      return sp;
    }

  /* Make sure that the callee and the caller are in the same kernel.  */
  CORE_ADDR pc = regcache_read_pc (regcache);
  const std::string current_kernel
    = intelgt_get_kernel_fingerprint (gdbarch, pc);
  const std::string callee_kernel
    = intelgt_get_kernel_fingerprint (gdbarch, funaddr);
  if (current_kernel != callee_kernel)
    error (_("Cannot call a function from a different kernel."));

  /* Allocate memory for two instructions in the scratch area.  The first is
     for the CALLA, and the second is the return address, where GDB inserts
     a breakpoint.  */
  CORE_ADDR calla_addr = scratch_area->alloc (2 * intelgt::MAX_INST_LENGTH);

  /* Set the dummy frame dtor right after scratch memory allocation,
     so that it gets called for any exception.  */
  lanes_mask_t mask = intelgt_active_lanes_mask (gdbarch, inferior_thread ());
  if (mask > UINT32_MAX)
    error (_("Active lanes mask 0x%" PRI_lanes_mask " is out of range."), mask);
  uint32_t current_ce = (uint32_t) mask;
  auto *infcall_cleanup_data
    = new intelgt_infcall_cleanup {gdbarch, calla_addr, current_ce};
  *arch_dummy_dtor = intelgt_infcall_dummy_dtor;
  *dtor_data = infcall_cleanup_data;

  /* Construct the dummy CALLA + NOP instructions.  */
  std::array<gdb_byte, 2 * intelgt::MAX_INST_LENGTH> buff {};

  uint32_t device_id = get_device_id (current_inferior ());
  gdb_byte *calla_inst = buff.data ();

  encode_calla (calla_inst, funaddr, regcache, device_id);
  int nop_offset = intelgt::inst_length (calla_inst, device_id);

  encode_nop (&buff[nop_offset], device_id);

  /* Inject the dummy CALLA instruction and the breakpoint in the
     reserved space.  */
  int err = target_write_memory (calla_addr, buff.data (), buff.size ());
  if (err != 0)
    error (_("Target failed to inject a dummy calla instruction at %s"),
	   paddress (gdbarch, calla_addr));

  /* Update the REAL_PC to execute the CALLA, which would make the function
     return to the next address.  Use that address as the BP_ADDR.  */
  *real_pc = calla_addr;
  *bp_addr = calla_addr + nop_offset;

  return sp;
}

/* Helper for 'intelgt_push_dummy_call' that unconditionally clears
   exception bits that could block an infcall.  */

static void
intelgt_clear_exception_bits (gdbarch *gdbarch, regcache *regcache)
{
  uint32_t device_id = get_device_id (gdbarch);
  intelgt::xe_version device_version = intelgt::get_xe_version (device_id);
  switch (device_version)
    {
    case intelgt::XE_HP:
    case intelgt::XE_HPG:
    case intelgt::XE_HPC:
    case intelgt::XE2:
    case intelgt::XE3:
    case intelgt::XE3P_XPC:
      {
	/* Clear any exceptions in CR0.1[16:31].  Otherwise, the function call
	   will be aborted, and the exception is reported instead.  */
	constexpr uint16_t cr0_1_exception_mask = 0x0;
	constexpr size_t offset = sizeof (uint32_t) + sizeof (uint16_t);
	intelgt_gdbarch_data *data = get_intelgt_gdbarch_data (gdbarch);

	intelgt_write_register_part (regcache, data->cr0_regnum, offset,
				     sizeof (cr0_1_exception_mask),
				     (gdb_byte *) &cr0_1_exception_mask,
				     _("Cannot write CR0.1."));
	return;
      }

    case intelgt::XE_INVALID:
      break;
    }

  error (_("Unsupported device id 0x%" PRIx32), device_id);
}

/* Intelgt implementation of the "push_dummy_call" method.  */

static CORE_ADDR
intelgt_push_dummy_call (gdbarch *gdbarch, value *function, regcache *regcache,
			 CORE_ADDR bp_addr, int nargs, value **args,
			 CORE_ADDR sp,
			 function_call_return_method return_method,
			 CORE_ADDR struct_addr)
{
  CORE_ADDR function_pc = function->address ();
  const unsigned int simd_width = get_simd_width_for_pc (function_pc);
  const int current_lane = inferior_thread ()->current_simd_lane ();
  /* The retval register (r26) is the first GRF register to be used
     for passing arguments.  */
  const int retval_regnum = get_intelgt_gdbarch_data (gdbarch)->retval_regnum;
  const unsigned int retval_regsize = register_size (gdbarch, retval_regnum);
  intelgt_gdbarch_data *data = get_intelgt_gdbarch_data (gdbarch);
  int framedesc_regnum = data->framedesc_base_regnum ();
  /* ADDRESS_SIZE is the size of an address in bytes.  */
  const int address_size = gdbarch_addr_bit (gdbarch) / 8;
  CORE_ADDR fe_sp = sp;

  /* Determine the reserved space for the returned struct.  This includes
     large vectors that do not fit into available return GRFs.  */
  CORE_ADDR reserved_struct_memory = 0;
  if (return_method == return_method_struct)
    reserved_struct_memory = fe_sp - struct_addr;

  /* Structures returned by values need to be allocated after arguments.
     Use the reserved space for pushing arguments, and then reallocate
     it again at the end of the frame for the return value.  */
  fe_sp = align_up (fe_sp - reserved_struct_memory, OWORD_SIZE);

  /* Push all struct objects (except for promoted structs) to the stack
     and save the corresponding addresses.  */
  std::vector<CORE_ADDR> obj_addrs;
  for (int index = 0; index < nargs; ++index)
    {
      type *arg_type = check_typedef (args[index]->type ());
      /* Type's length is the size of the argument in bytes.  */
      int len = arg_type->length ();

      /* For argument structs, a maximum size of 128-bits (16-bytes)
	 is used for the promotion check.  */
      if (class_or_union_p (arg_type)
	  && !is_a_promotable_small_struct (arg_type,
					    PROMOTABLE_STRUCT_MAX_SIZE))
	{
	  const gdb_byte *val = args[index]->contents ().data ();

	  obj_addrs.push_back (fe_sp + current_lane * len);
	  int err = target_write_memory (fe_sp + current_lane * len,
					 val, len);
	  if (err != 0)
	    error ("Target failed to write on the stack: "
		   "arg %d of type %s", index, arg_type->name ());

	  fe_sp += align_up (len * simd_width, OWORD_SIZE);
	}
    }

  /* Copying arguments into registers.  The current IGC implementation
     uses a maximum of 12 GRF registers to pass arguments, which are r26 and
     onwards.  The rest of the arguments are pushed to the FE stack.  */
  int obj_index = 0;
  int regnum = retval_regnum;
  auto grf = grf_handler (retval_regsize, regcache, simd_width);

  for (int argnum = 0; argnum < nargs; ++argnum)
    {
      type *arg_type = check_typedef (args[argnum]->type ());
      /* Compute the required number of registers to store the argument.  */
      int required_registers
	= get_argument_required_registers (gdbarch, arg_type);
      /* LEN is the size of the argument in bytes.  */
      int len = arg_type->length ();
      const gdb_byte *val = args[argnum]->contents ().data ();

      /* If the argument can fit into the remaining GRFs then it needs to be
	 copied there.  */
      if (required_registers + regnum
	  <= retval_regnum + INTELGT_MAX_GRF_REGS_FOR_ARGS)
	{
	  /* First available GRF register to write data into.  */
	  int target_regnum = regnum;

	  if (is_a_promotable_small_struct (arg_type,
					    PROMOTABLE_STRUCT_MAX_SIZE))
	    grf.write_small_struct (target_regnum, arg_type, val);

	  /* The argument has been pushed to the FE stack, and its
	     reference needs to be passed to the register.  */
	  else if (class_or_union_p (arg_type))
	    grf.write_primitive (target_regnum, address_size,
			       (const gdb_byte *) &obj_addrs[obj_index++]);

	  /* Write vector elements to GRFs.  */
	  else if (arg_type->is_vector ())
	    grf.write_vector (target_regnum, arg_type, val);

	  /* Write primitive values to GRFs.  */
	  else if (len <= 8)
	    grf.write_primitive (target_regnum, len, val);

	  else
	    error ("unexpected type %s of arg %d", arg_type->name (), argnum);

	  /* Move to the next available register.  */
	  regnum += required_registers;
	}
      else
	{
	  /* Push the argument to the FE stack when it does not fit
	     in the space left within GRFs.  */

	  if (is_a_promotable_small_struct (arg_type,
					    PROMOTABLE_STRUCT_MAX_SIZE))
	    fe_sp = fe_stack_write_small_struct (fe_sp, arg_type, val,
						 simd_width);
	  else if (class_or_union_p (arg_type))
	    {
	      /* The object has been previously pushed to the stack, now push
		 its saved address to be aligned with the rest of the
		 arguments in the stack.  */
	      gdb_byte *obj_addr = (gdb_byte *) &obj_addrs[obj_index++];
	      fe_sp = fe_stack_write_primitive (fe_sp, address_size, obj_addr,
						simd_width);
	    }
	  else if (arg_type->is_vector ())
	    fe_sp = fe_stack_write_vector (fe_sp, arg_type, val, simd_width);

	  else if (len <= 8)
	    fe_sp = fe_stack_write_primitive (fe_sp, len, val, simd_width);

	  else
	    error ("unexpected type %s of arg %d", arg_type->name (), argnum);
	}
    }

  /* Reallocate space for structures returned by values.  */
  fe_sp = align_up (fe_sp + reserved_struct_memory, OWORD_SIZE);

  /* Update the FE frame pointer (framedesc.fe_fp).  */
  struct_elt elt
    = lookup_struct_elt (data->get_framedesc_type (regcache), "fe_fp", 0);
  intelgt_write_register_part (regcache, framedesc_regnum, elt.offset / 8,
			       elt.field->type ()->length (),
			       (gdb_byte *) &fe_sp,
			       _("Cannot store FE frame pointer."));

  /* Update the FE stack pointer (framedesc.fe_sp).  */
  elt = lookup_struct_elt (data->get_framedesc_type (regcache), "fe_sp", 0);
  intelgt_write_register_part (regcache, framedesc_regnum, elt.offset / 8,
			       elt.field->type ()->length (),
			       (gdb_byte *) &fe_sp,
			       _("Cannot store FE stack pointer."));

  /* Clear potentially set exception bits to allow the infcall to run.  */
  intelgt_clear_exception_bits (gdbarch, regcache);

  return fe_sp;
}

/* Intelgt implementation of the "reserve_stack_space" method.  The SIMD
   width needs to be considered when reserving memory for VALUE_TYPE.  */

static CORE_ADDR
intelgt_reserve_stack_space (gdbarch *gdbarch, const type *value_type,
			     CORE_ADDR &sp)
{
  const unsigned int simd_width = inferior_thread ()->get_simd_width ();

  /* Make sure the stack is aligned.  */
  sp = align_up (sp, OWORD_SIZE);
  CORE_ADDR struct_addr = sp;
  sp = align_up (sp + value_type->length () * simd_width, OWORD_SIZE);

  return struct_addr;
}

/* Intelgt implementation of the "get_inferior_call_return_value" method.  */

static value *
intelgt_get_inferior_call_return_value (gdbarch *gdbarch,
					call_return_meta_info *ri)
{
  value *retval = nullptr;

  if (ri->value_type->code () == TYPE_CODE_VOID)
    retval = value::allocate (ri->value_type);
  else
    {
      thread_info *thr = inferior_thread ();
      bool stack_temporaries = thread_stack_temporaries_enabled_p (thr);

      intelgt_return_value_as_value (ri->gdbarch, ri->function, ri->value_type,
				     get_thread_regcache (thr),
				     &retval, nullptr);

      if (stack_temporaries && class_or_union_p (ri->value_type))
	{
	  /* Force class/union return values onto the stack so methods can
	     be called on them (requires a memory address for "this").
	     See default_get_inferior_call_return_value in infcall.c.  */
	  retval->force_lval (ri->struct_addr);
	  push_thread_stack_temporary (thr, retval);
	}
    }

  gdb_assert (retval != nullptr);
  return retval;
}

/* See GRF_HANDLER declaration.  */

void
grf_handler::read_small_struct (int regnum, type *valtype, gdb_byte *buff)
{
  handle_small_struct (regnum, nullptr, buff, valtype);
}

/* See GRF_HANDLER declaration.  */

void
grf_handler::write_small_struct (int regnum, type *valtype,
				 const gdb_byte *buff)
{
  handle_small_struct (regnum, buff, nullptr, valtype);
}

/* See GRF_HANDLER declaration.  */

void
grf_handler::read_vector (int regnum, type *valtype, gdb_byte *buff)
{
  handle_vector (regnum, nullptr, buff, valtype);
}

/* See GRF_HANDLER declaration.  */

void
grf_handler::write_vector (int regnum, type *valtype, const gdb_byte *buff)
{
  handle_vector (regnum, buff, nullptr, valtype);
}

/* See GRF_HANDLER declaration.  */

void
grf_handler::read_primitive (int regnum, int len, gdb_byte *buff)
{
  handle_primitive (regnum, nullptr, buff, len);
}

/* See GRF_HANDLER declaration.  */

void
grf_handler::write_primitive (int regnum, int len, const gdb_byte *buff)
{
  handle_primitive (regnum, buff, nullptr, len);
}

/* See GRF_HANDLER declaration.  */

void
grf_handler::handle_small_struct (int regnum, const gdb_byte *buff_read,
				  gdb_byte *buff_write, type *valtype)
{
  /* The vectorized return value is stored at this register and onwards.  */
  const int simd_lane = inferior_thread ()->current_simd_lane ();

  /* Small structures are stored in the GRF registers with SoA
     layout.  Example:
     s.a s.a... s.a  s.b s.b... s.b  s.c s.c... s.c.  */

  int reg_offset = 0;
  int target_regnum = regnum;
  int n_fields = valtype->num_fields ();
  gdb::array_view<field> fields = valtype->fields ();

  /* Loop over all structure fields.  */
  for (int field_idx = 0; field_idx < n_fields; ++field_idx)
    {
      /* FIELD_REG_OFFSET and FIELD_REGNUM are the local register
	 offset and the register number for writing the current
	 field.  */
      int field_reg_offset = reg_offset;
      int field_regnum = target_regnum;

      type *field_type = check_typedef (valtype->field (field_idx).type ());
      int field_len = field_type->length ();

      /* Total field size after SIMD vectorization.  */
      int mem_occupation = m_simd_width * get_field_total_memory (
	valtype, field_idx);

      int lane_offset = simd_lane * field_len;

      field_regnum += (reg_offset + lane_offset) / m_reg_size;
      field_reg_offset = (reg_offset + lane_offset) % m_reg_size;

      /* Prepare the TARGET_REGNUM and the REG_OFFSET for
	 the next field.  */
      target_regnum += (reg_offset + mem_occupation) / m_reg_size;
      reg_offset = (reg_offset + mem_occupation) % m_reg_size;

      /* Determine the offset of the field within the struct
	 in bytes.  */
      int current_pos = fields[field_idx].loc_bitpos () / 8;

      /* Read from the corresponding part of register.  */
      if (buff_write != nullptr)
	intelgt_read_register_part (m_regcache, field_regnum,
				    field_reg_offset, field_len,
				    buff_write + current_pos,
				    _("Cannot read a register."));

      /* Write to the corresponding part of register.  */
      else if (buff_read != nullptr)
	intelgt_write_register_part (m_regcache, field_regnum, field_reg_offset,
				     field_len, buff_read + current_pos,
				     _("Cannot store a register"));
    }
}

/* See GRF_HANDLER declaration.  */

void
grf_handler::handle_vector (int regnum, const gdb_byte *buff_read,
			    gdb_byte *buff_write, type *valtype)
{
  const int current_lane = inferior_thread ()->current_simd_lane ();
  int target_regnum = regnum;

  /* Vectors are stored in GRFs with the Structure of Arrays (SoA) layout.  */

  int len = valtype->length ();
  /* Length in bytes of an element in the vector.  */
  int element_len = valtype->target_type ()->length ();
  /* Number of elements in the vector.  */
  int n_elements = len / element_len;

  for (int element_idx = 0; element_idx < n_elements; ++element_idx)
    {
      int lane_offset = current_lane * element_len;
      int total_offset
	  = lane_offset + element_idx * element_len * m_simd_width;
      int reg_offset = total_offset % m_reg_size;

      /* Move to read / write on the right register.  */
      target_regnum = regnum + total_offset / m_reg_size;

      /* Read from the corresponding part of register.  */
      if (buff_write != nullptr)
	intelgt_read_register_part (m_regcache, target_regnum, reg_offset,
				    element_len,
				    buff_write + element_idx * element_len,
				    _("Cannot read a register"));

      /* Write to the corresponding part of register.  */
      else if (buff_read != nullptr)
	intelgt_write_register_part (m_regcache, target_regnum, reg_offset,
				     element_len,
				     buff_read + element_idx * element_len,
				     _("Cannot store a register"));
    }
}

/* See GRF_HANDLER declaration.  */

void
grf_handler::handle_primitive (int regnum, const gdb_byte *buff_read,
			     gdb_byte *buff_write, int len)
{
  const int current_lane = inferior_thread ()->current_simd_lane ();
  int lane_offset = current_lane * len;
  int reg_offset = lane_offset % m_reg_size;

  /* Move to read / write on the right register.  */
  int target_regnum = regnum + lane_offset / m_reg_size;

  /* Read from from the corresponding part of the register.  */
  if (buff_write != nullptr)
    intelgt_read_register_part (m_regcache, target_regnum, reg_offset,
				len, buff_write,
				_("Cannot read a register"));

  /* Write to the corresponding part of the register.  */
  else if (buff_read != nullptr)
    intelgt_write_register_part (m_regcache, target_regnum, reg_offset,
				 len, buff_read,
				 _("Cannot store a register"));
}

static CORE_ADDR
fe_stack_handle_vector (CORE_ADDR addr, type *valtype,
			const gdb_byte *buff_read, gdb_byte *buff_write,
			const unsigned int simd_width)
{
  gdb_assert (valtype->is_vector ());
  gdb_assert ((buff_read == nullptr) != (buff_write == nullptr));

  /* Vectors are copied to stack with the SoA layout.  */

  const int current_lane = inferior_thread ()->current_simd_lane ();
  int len = valtype->length ();
  CORE_ADDR fe_addr = addr;

  /* Length in bytes of an element in the vector.  */
  int target_type_len = valtype->target_type ()->length ();
  /* Number of elements in the vector.  */
  int n_elements = len / target_type_len;

  for (int element_idx = 0; element_idx < n_elements; ++element_idx)
    {
      int lane_offset = current_lane * target_type_len;

      int total_offset
	  = lane_offset + element_idx * target_type_len * simd_width;

      if (buff_read != nullptr)
	{
	  /* Location of the element in the vector.  */
	  const gdb_byte *element_addr
	      = buff_read + element_idx * target_type_len;
	  int err = target_write_memory (fe_addr + total_offset, element_addr,
					 target_type_len);
	  if (err != 0)
	    error ("Target failed to write vector on the stack: "
		   "type %s of length %d",
		   valtype->name (), len);
	}
      else if (buff_write != nullptr)
	{
	  /* Location of the element in the vector.  */
	  gdb_byte *element_addr = buff_write
				   + element_idx * target_type_len;
	  int err = target_read_memory (fe_addr + total_offset, element_addr,
					 target_type_len);
	  if (err != 0)
	    error ("Target failed to read vector from the stack: "
		   "type %s of length %d",
		   valtype->name (), len);
	}
    }

  /* Align the stack.  */
  fe_addr = align_up (fe_addr + len * simd_width, OWORD_SIZE);
  return fe_addr;
}

static CORE_ADDR
fe_stack_handle_primitive (CORE_ADDR addr, int len, const gdb_byte *buff_read,
			   gdb_byte *buff_write,
			   const unsigned int simd_width)
{
  gdb_assert (len <= 8);
  gdb_assert ((buff_read == nullptr) != (buff_write == nullptr));

  const int current_lane = inferior_thread ()->current_simd_lane ();
  CORE_ADDR fe_addr = addr;

  if (buff_read != nullptr)
    {
      int err
	  = target_write_memory (fe_addr + current_lane * len, buff_read, len);
      if (err != 0)
	error ("Target failed to write bytes on the stack: "
	       "length %d to address 0x%lx", len, addr);
    }
  else if (buff_write != nullptr)
    {
      int err
	= target_read_memory (fe_addr + current_lane * len, buff_write, len);
      if (err != 0)
	error ("Target failed to read bytes from the stack: "
	       "length %d from address 0x%lx", len, addr);
    }

  /* Align the stack.  */
  fe_addr += align_up (len * simd_width, OWORD_SIZE);
  return fe_addr;
}

static CORE_ADDR
fe_stack_handle_small_struct (CORE_ADDR addr, type *valtype,
			      const gdb_byte *buff_read, gdb_byte *buff_write,
			      const unsigned int simd_width)
{
  gdb_assert (is_a_promotable_small_struct (valtype,
					    PROMOTABLE_STRUCT_MAX_SIZE));
  gdb_assert ((buff_read == nullptr) != (buff_write == nullptr));

  /* Promotable structures are stored in the stack with SoA layout.
     Example:
     s.a s.a... s.a  s.b s.b... s.b  s.c s.c... s.c.  */

  const int current_lane = inferior_thread ()->current_simd_lane ();

  int n_fields = valtype->num_fields ();
  gdb::array_view<field> fields = valtype->fields ();
  CORE_ADDR fe_addr = addr;

  /* Loop over all structure fields.  */
  for (int field_idx = 0; field_idx < n_fields; ++field_idx)
    {
      type *field_type = check_typedef (valtype->field (field_idx).type ());
      int field_len = field_type->length ();

      /* Determine the offset of the field within the struct
	 in bytes.  */
      int current_pos = fields[field_idx].loc_bitpos () / 8;

      if (buff_read != nullptr)
	{
	  /* Write the current field on the stack.  */
	  int err = target_write_memory (fe_addr + current_lane * field_len,
					 buff_read + current_pos, field_len);
	  if (err != 0)
	    error ("Target failed to write struct on the stack: "
		   "type %s of length %lu",
		   valtype->name (), valtype->length ());
	}
      else if (buff_write != nullptr)
	{
	  /* Write the current field on the stack.  */
	  int err = target_read_memory (fe_addr + current_lane * field_len,
					 buff_write + current_pos, field_len);
	  if (err != 0)
	    error ("Target failed to read struct from the stack: "
		   "type %s of length %lu",
		   valtype->name (), valtype->length ());
	}

      /* Update the stack pointer for the next field while
	 considering the structure intra/inter-padding.  */
      int mem_occupation
	= simd_width * get_field_total_memory (valtype, field_idx);
      fe_addr += mem_occupation;
    }

  /* Align the stack.  */
  fe_addr = align_up (fe_addr, OWORD_SIZE);

  return fe_addr;
}

/* Helper function to return the device id using the inferior.  */

[[maybe_unused]]
static uint32_t
get_device_id (inferior *inferior)
{
  intelgt_inferior_data *inf_data = get_intelgt_inferior_data (inferior);
  if (inf_data->device_id == 0u)
    inf_data->device_id = get_device_id (inferior->arch ());

  return inf_data->device_id;
}

/* Helper function to return the device id using GDBARCH.  */

static uint32_t
get_device_id (gdbarch *gdbarch)
{
  const target_desc *tdesc = gdbarch_target_desc (gdbarch);
  const tdesc_device *device_info = tdesc_device_info (tdesc);
  if (!device_info->target_id.has_value ())
    error (_("A target id for the device is required."));

  return *device_info->target_id;
}

/* Return the entry point of the kernel.
   Throw if DBG0.1 or isabase cannot be read.  */

static CORE_ADDR
intelgt_kernel_entry_point ()
{
  std::string error_msg = _("Cannot read kernel entry address.");
  if (inferior_ptid == null_ptid)
    error ("%s", error_msg.c_str ());

  regcache *regcache = get_thread_regcache (inferior_thread ());
  gdbarch *arch = regcache->arch ();
  intelgt_gdbarch_data *data = get_intelgt_gdbarch_data (arch);

  CORE_ADDR kernel_entry_address = 0x0;
  intelgt_read_register_part (regcache, data->dbg0_regnum,
			      sizeof (uint32_t), sizeof (uint32_t),
			      (gdb_byte *) &kernel_entry_address,
			      error_msg.c_str ());
  if (is_heapless (regcache))
    {
      /* In heapless mode, the kernel entry address is available as virtual
	 64b address in dbg0.{1,2}.  */
      uint32_t dbg0_2 = 0u;
      intelgt_read_register_part (regcache, data->dbg0_regnum,
				  2 * sizeof (uint32_t), sizeof (uint32_t),
				  (gdb_byte *) &dbg0_2, error_msg.c_str ());
      kernel_entry_address += ((CORE_ADDR) dbg0_2) << 32;
    }
  else
    kernel_entry_address += intelgt_get_isabase (regcache);

  bound_minimal_symbol kernel_symbol
    = lookup_minimal_symbol_by_pc (kernel_entry_address);

  /* Return the address of the kernel symbol, if we found one.  */
  if (kernel_symbol.minsym != nullptr)
    return kernel_symbol.value_address ();

  /* Otherwise, return the address we just constructed.  */
  return kernel_entry_address;
}

/* Implementation of gdbarch_entry_point method.  */

static bool
intelgt_entry_point (CORE_ADDR *entry_p)
{
  try
    {
      *entry_p = intelgt_kernel_entry_point ();
      return true;
    }
  catch (const gdb_exception_error &e)
    {
      dprintf ("%s", e.message->c_str ());
      return false;
    }
}

namespace intelgt_implicit_args
{
/* Read a field of type T from the blob at the given offset.
   Errors if the field extends beyond the blob size.  */

template<typename T>
static T
read_field (const gdb::byte_vector &blob, bfd_endian byte_order,
	    size_t offset, const char *field_name)
{
  const size_t size = sizeof (T);
  if ((offset + size) > blob.size ())
    error (_("Implicit arguments field '%s' at offset %zu "
	     "(size %zu) extends beyond buffer size %zu."),
	   field_name, offset, size, blob.size ());
  return static_cast<T> (extract_unsigned_integer (blob.data () + offset, size,
						   byte_order));
}

/* Macro to read a field from an implicit_args struct, automatically
   providing the field name for error messages.  */
#define READ_FIELD(type, blob, byte_order, struct_type, field) \
  read_field<type> ((blob), (byte_order), \
		    offsetof (struct_type, field), #field)

/* Return the SIMD width from the cached implicit args.  */

static uint8_t
get_simd_width (gdbarch *gdbarch, const gdb::byte_vector &blob,
		bfd_endian byte_order)
{
  uint8_t version = READ_FIELD (uint8_t, blob, byte_order,
				implicit_args_header, struct_version);
  switch (version)
    {
    case 0:
    case 1:
      {
	static_assert (offsetof (implicit_args_v0, simd_width)
		       == offsetof (implicit_args_v1, simd_width));
	uint8_t simd_width = READ_FIELD (uint8_t, blob, byte_order,
					 implicit_args_v0, simd_width);
	/* We expect SIMD width be only 1, 8, 16, or 32.  */
	if (simd_width != 1 && simd_width != 8 && simd_width != 16
	    && simd_width != 32)
	  error (_("Implicit arguments simd_width %d is not expected"),
		 simd_width);
	return simd_width;
      }
    }

  error (_("Unsupported implicit arguments version %d."), version);
}

/* Return the local size from the cached implicit args.  */

static std::array<uint32_t, 3>
get_local_size (const gdb::byte_vector &blob, bfd_endian byte_order)
{
  uint8_t version = READ_FIELD (uint8_t, blob, byte_order,
				implicit_args_header, struct_version);
  switch (version)
    {
    case 0:
    case 1:
      {
	/* Assert that V0 and V1 have the same layout for these fields.  */
	static_assert (offsetof (implicit_args_v0, local_size_x)
		       == offsetof (implicit_args_v1, local_size_x));
	static_assert (offsetof (implicit_args_v0, local_size_y)
		       == offsetof (implicit_args_v1, local_size_y));
	static_assert (offsetof (implicit_args_v0, local_size_z)
		       == offsetof (implicit_args_v1, local_size_z));

	uint32_t x = READ_FIELD (uint32_t, blob, byte_order,
				 implicit_args_v0, local_size_x);
	uint32_t y = READ_FIELD (uint32_t, blob, byte_order,
				 implicit_args_v0, local_size_y);
	uint32_t z = READ_FIELD (uint32_t, blob, byte_order,
				 implicit_args_v0, local_size_z);
	return  { x, y, z };
      }
    }

    error (_("Unsupported implicit arguments version %d."), version);
}

/* Return the global size from the cached implicit args.  */

static std::array<uint64_t, 3>
get_global_size (const gdb::byte_vector &blob, bfd_endian byte_order)
{
  uint8_t version = READ_FIELD (uint8_t, blob, byte_order,
				implicit_args_header, struct_version);
  switch (version)
    {
    case 0:
    case 1:
      {
	/* Assert that V0 and V1 have the same layout for these fields.  */
	static_assert (offsetof (implicit_args_v0, global_size_x)
		       == offsetof (implicit_args_v1, global_size_x));
	static_assert (offsetof (implicit_args_v0, global_size_y)
		       == offsetof (implicit_args_v1, global_size_y));
	static_assert (offsetof (implicit_args_v0, global_size_z)
		       == offsetof (implicit_args_v1, global_size_z));

	uint64_t x = READ_FIELD (uint64_t, blob, byte_order,
				 implicit_args_v0, global_size_x);
	uint64_t y = READ_FIELD (uint64_t, blob, byte_order,
				 implicit_args_v0, global_size_y);
	uint64_t z = READ_FIELD (uint64_t, blob, byte_order,
				 implicit_args_v0, global_size_z);
	return  { x, y, z };
      }
    }

    error (_("Unsupported implicit arguments version %d."), version);
}

/* Return the address of the implicit args structure.  */

static CORE_ADDR
get_address (gdbarch *gdbarch, thread_info *tp)
{
  regcache *regcache = get_thread_regcache (tp);
  intelgt_gdbarch_data *data = get_intelgt_gdbarch_data (gdbarch);
  uint64_t implicit_args_address = 0;
  std::string error_msg = _("Cannot read implicit arguments.");

  uint32_t device_id = get_device_id (gdbarch);
  intelgt::xe_version device_version = intelgt::get_xe_version (device_id);

  switch (device_version)
    {
    case intelgt::XE_HP:
    case intelgt::XE_HPG:
    case intelgt::XE_HPC:
    case intelgt::XE2:
    case intelgt::XE3:
    case intelgt::XE3P_XPC:
      {
	if (is_heapless (regcache))
	  {
	    /* In heapless mode, the implicit arguments address is stored
	       as a virtual 64b address in r0.{14,15}.  */
	    intelgt_read_register_part (regcache, data->r0_regnum,
					14 * sizeof (uint32_t),
					sizeof (uint64_t),
					(gdb_byte *) &implicit_args_address,
					error_msg.c_str ());
	    return (CORE_ADDR) implicit_args_address;
	  }

	/* The implicit arguments address is stored as
	   r0.0[31:6] as a general state offset.  */
	intelgt_read_register_part (regcache, data->r0_regnum, 0,
				    sizeof (uint32_t),
				    (gdb_byte *) &implicit_args_address,
				    error_msg.c_str ());

	/* Mask out the lowest 6 bits.  */
	implicit_args_address &= ~0x3f;

	/* Adjust with genstbase.  */
	uint64_t genstbase;
	intelgt_read_register_part (regcache, data->genstbase_regnum, 0,
				    sizeof (uint64_t), (gdb_byte *) &genstbase,
				    error_msg.c_str ());
	implicit_args_address += genstbase;
	return (CORE_ADDR) implicit_args_address;
      }

    case intelgt::XE_INVALID:
      break;
    }
  error (_("Unsupported device id 0x%" PRIx32), device_id);
}

/* Construct the key for the thread TP and the implicit args
   address ADDRESS.  */

static std::string
make_key (gdbarch *gdbarch, thread_info *tp, CORE_ADDR address)
{
  /* Construct the key in the cache.  */
  return (std::to_string (tp->inf->num) + std::to_string (address));
}

/* Construct the key for the thread TP.  */

static std::string
make_key (gdbarch *gdbarch, thread_info *tp)
{
  CORE_ADDR address = get_address (gdbarch, tp);

  return make_key (gdbarch, tp, address);
}

/* Get the overall number of uint16_t elements in a single local id entry.
   This includes the placeholder ("reserved") values for SIMD 8 case.
   For different SIMD widths the local ID entry in the table looks as:
   SIMD-1:

     struct local_id {
       uint16_t lx;
       uint16_t ly;
       uint16_t lz;
     };

   SIMD-8:

    struct local_id {
      uint16_t lx[8];
      uint16_t <reserved>[8];
      uint16_t ly[8];
      uint16_t <reserved>[8];
      uint16_t lz[8];
      uint16_t <reserved>[8];
    };

  SIMD-16 and SIMD-32:

    struct local_id {
      uint16_t lx[<simd-width>];
      uint16_t ly[<simd-width>];
      uint16_t lz[<simd-width>];
    };

  We store local ID table as a flat list, so we do not care about its
  internal structure.

  Return the flat vector size of a single (x, y, z) entry.  */

static unsigned int
local_id_entry_length (unsigned int simd_width)
{
  switch (simd_width)
    {
    case 1:
      return 3;
    case 8:
      return 8 * 2 * 3;
    case 16:
      return 16 * 3;
    case 32:
      return 32 * 3;
    default:
      error (_("Unexpected SIMD width %d."), simd_width);
    }
}

/* Read the number of threads in a workgroup.  Local ID table has that many
   entries.  */

static uint8_t
read_local_id_table_length (gdbarch *gdbarch, thread_info *tp)
{
  uint8_t local_id_table_length;
  regcache *regcache = get_thread_regcache (tp);
  intelgt_gdbarch_data *data = get_intelgt_gdbarch_data (gdbarch);

  uint32_t device_id = get_device_id (gdbarch);
  intelgt::xe_version device_version = intelgt::get_xe_version (device_id);

  switch (device_version)
    {
    case intelgt::XE_HP:
    case intelgt::XE_HPG:
    case intelgt::XE_HPC:
    case intelgt::XE2:
    case intelgt::XE3:
    case intelgt::XE3P_XPC:
      intelgt_read_register_part (
	regcache, data->r0_regnum,
	2 * sizeof (uint32_t) + 3 * sizeof (uint8_t), sizeof (uint8_t),
	(gdb_byte *) &local_id_table_length,
	_("Cannot read number of elements in local ID table."));
      return local_id_table_length;

    case intelgt::XE_INVALID:
      break;
    }

  error (_("Unexpected device id 0x%" PRIx32), device_id);
}

/* Read the local ID table as raw bytes.

   The local ID table is a table of different combinations of work item
   local IDs within a workgroup.  These combinations are the same for all
   workgroups.

   An entry of the local ID table is a struct with 3 or 6 fields,
   depending on the SIMD width.
   See the comment to local_id_entry_length for the details.

   We store the local ID table as raw bytes and decode on-demand.  */

static gdb::byte_vector
read_local_id_table (gdbarch *gdbarch, thread_info *tp,
		     uint8_t simd_width, uint64_t local_id_table_ptr)
{
  /* If the pointer is null, return an empty vector.  The caller
     will handle the unavailability gracefully.  */
  if (local_id_table_ptr == 0ull)
    {
      dprintf ("Local ID table pointer is null.");
      return {};
    }

  uint8_t local_id_table_length = read_local_id_table_length (gdbarch, tp);

  dprintf ("Number of elements in local ID table: %u", local_id_table_length);

  /* The vector-length of one entry in the local ID table.  */
  const size_t local_id_entry_len = local_id_entry_length (simd_width);

  /* The number of uint16_t elements to read for the complete
     local ID table.  */
  const size_t elements_to_read = local_id_table_length * local_id_entry_len;

  /* Read the raw local ID table.  */
  const size_t bytes_to_read = sizeof (uint16_t) * elements_to_read;
  gdb::byte_vector local_ids_raw (bytes_to_read);
  int err = target_read_memory (local_id_table_ptr,
				local_ids_raw.data (), bytes_to_read);
  if (err != 0)
    {
      warning (_("Cannot read local ID table at address %s."),
	       paddress (gdbarch, local_id_table_ptr));
      return {};
    }

  return local_ids_raw;
}

/* Read the implicit args for thread TP and store in the global cache.  */

static void
read_args (gdbarch *gdbarch, thread_info *tp)
{
  const bfd_endian byte_order = gdbarch_byte_order (gdbarch);
  CORE_ADDR args_address = get_address (gdbarch, tp);

  dprintf ("Implicit args address: %s (inferior %d)",
	   paddress (gdbarch, args_address), tp->inf->num);

  const std::string cache_key = make_key (gdbarch, tp, args_address);
  /* We should not re-read the same implicit arguments.  */
  gdb_assert (implicit_args_cache.count (cache_key) == 0);

  /* Read header first to determine struct size.  Use a raw buffer and
     read_field to be consistent with how we parse the rest of the blob.  */
  gdb::byte_vector header_buf (sizeof (implicit_args_header));
  if (target_read_memory (args_address, header_buf.data (),
			  header_buf.size ()) != 0)
    error (_("Could not read implicit args header at address %s."),
	   paddress (gdbarch, args_address));

  /* struct_size is the size in bytes.  */
  uint8_t struct_size = READ_FIELD (uint8_t, header_buf, byte_order,
				    implicit_args_header, struct_size);
  gdb::byte_vector args_blob (struct_size);
  if (target_read_memory (args_address, args_blob.data (), struct_size) != 0)
    error (_("Could not read implicit args at address %s."),
	   paddress (gdbarch, args_address));

  /* Extract fields needed for local ID table.  Version determines which
     struct layout to use.  */
  uint8_t version = READ_FIELD (uint8_t, args_blob, byte_order,
				implicit_args_header, struct_version);

  uint8_t simd_width;
  uint64_t local_id_ptr;

  switch (version)
    {
    case 0:
    case 1:
      static_assert (offsetof (implicit_args_v0, simd_width)
		     == offsetof (implicit_args_v1, simd_width));
      simd_width = READ_FIELD (uint8_t, args_blob, byte_order,
			       implicit_args_v0, simd_width);
      local_id_ptr = READ_FIELD (uint64_t, args_blob, byte_order,
				 implicit_args_v0, local_id_table_ptr);
      break;
    default:
      error (_("Unsupported implicit arguments version %d."), version);
    }

  /* Read the local IDs as raw bytes.  */
  gdb::byte_vector local_ids
    = read_local_id_table (gdbarch, tp, simd_width, local_id_ptr);

  /* Cache both implicit args blob and local IDs.  */
  implicit_args_cache[cache_key]
    = std::make_pair (std::move (args_blob), std::move (local_ids));
}

#if GDB_SELF_TEST
namespace selftests
{

/* Initialize common fields in a test blob.  Works for any implicit_args
   struct version that has local_size and global_size fields.  */

template<typename ImplicitArgsType>
static void
init_test_blob_common (gdb::byte_vector &blob, bfd_endian byte_order,
		       uint8_t version)
{
  blob[offsetof (ImplicitArgsType, header.struct_size)]
    = sizeof (ImplicitArgsType);
  blob[offsetof (ImplicitArgsType, header.struct_version)] = version;
  blob[offsetof (ImplicitArgsType, num_work_dim)] = 3;

  /* Set local_size_x = 256, local_size_y = 4, local_size_z = 1.  */
  store_unsigned_integer (&blob[offsetof (ImplicitArgsType, local_size_x)],
			  sizeof (uint32_t), byte_order, 256);
  store_unsigned_integer (&blob[offsetof (ImplicitArgsType, local_size_y)],
			  sizeof (uint32_t), byte_order, 4);
  store_unsigned_integer (&blob[offsetof (ImplicitArgsType, local_size_z)],
			  sizeof (uint32_t), byte_order, 1);

  /* Set global_size_x = 1024, global_size_y = 512, global_size_z = 2.  */
  store_unsigned_integer (&blob[offsetof (ImplicitArgsType, global_size_x)],
			  sizeof (uint64_t), byte_order, 1024);
  store_unsigned_integer (&blob[offsetof (ImplicitArgsType, global_size_y)],
			  sizeof (uint64_t), byte_order, 512);
  store_unsigned_integer (&blob[offsetof (ImplicitArgsType, global_size_z)],
			  sizeof (uint64_t), byte_order, 2);
}

/* Create a valid V0 test blob with known values.  */

static gdb::byte_vector
create_test_blob_v0 (bfd_endian byte_order)
{
  gdb::byte_vector blob (sizeof (implicit_args_v0), 0);
  init_test_blob_common<implicit_args_v0> (blob, byte_order, 0);

  /* V0-specific: set simd_width.  */
  blob[offsetof (implicit_args_v0, simd_width)] = 32;

  return blob;
}

/* Test read_field reads correct values from a blob.  */

static void
test_read_field_basic ()
{
  gdb::byte_vector blob = create_test_blob_v0 (BFD_ENDIAN_LITTLE);

  /* Test reading single-byte fields.  */
  uint8_t simd_width = READ_FIELD (uint8_t, blob, BFD_ENDIAN_LITTLE,
				   implicit_args_v0, simd_width);
  SELF_CHECK (simd_width == 32);

  uint8_t num_work_dim = READ_FIELD (uint8_t, blob, BFD_ENDIAN_LITTLE,
				     implicit_args_v0, num_work_dim);
  SELF_CHECK (num_work_dim == 3);

  /* Test reading 32-bit fields.  */
  uint32_t local_x = READ_FIELD (uint32_t, blob, BFD_ENDIAN_LITTLE,
				 implicit_args_v0, local_size_x);
  SELF_CHECK (local_x == 256);

  uint32_t local_y = READ_FIELD (uint32_t, blob, BFD_ENDIAN_LITTLE,
				 implicit_args_v0, local_size_y);
  SELF_CHECK (local_y == 4);

  /* Test reading 64-bit fields.  */
  uint64_t global_x = READ_FIELD (uint64_t, blob, BFD_ENDIAN_LITTLE,
				  implicit_args_v0, global_size_x);
  SELF_CHECK (global_x == 1024);
}

/* Test read_field with big endian byte order.  */

static void
test_read_field_endian ()
{
  gdb::byte_vector blob_le = create_test_blob_v0 (BFD_ENDIAN_LITTLE);
  gdb::byte_vector blob_be = create_test_blob_v0 (BFD_ENDIAN_BIG);

  /* Single-byte fields should be the same regardless of endianness.  */
  uint8_t simd_le = READ_FIELD (uint8_t, blob_le, BFD_ENDIAN_LITTLE,
				implicit_args_v0, simd_width);
  uint8_t simd_be = READ_FIELD (uint8_t, blob_be, BFD_ENDIAN_BIG,
				implicit_args_v0, simd_width);
  SELF_CHECK (simd_le == simd_be);
  SELF_CHECK (simd_le == 32);

  /* Multi-byte fields need matching endianness.  */
  uint32_t local_x_le = READ_FIELD (uint32_t, blob_le, BFD_ENDIAN_LITTLE,
				    implicit_args_v0, local_size_x);
  uint32_t local_x_be = READ_FIELD (uint32_t, blob_be, BFD_ENDIAN_BIG,
				    implicit_args_v0, local_size_x);
  SELF_CHECK (local_x_le == 256);
  SELF_CHECK (local_x_be == 256);

  uint64_t global_x_le = READ_FIELD (uint64_t, blob_le, BFD_ENDIAN_LITTLE,
				     implicit_args_v0, global_size_x);
  uint64_t global_x_be = READ_FIELD (uint64_t, blob_be, BFD_ENDIAN_BIG,
				     implicit_args_v0, global_size_x);
  SELF_CHECK (global_x_le == 1024);
  SELF_CHECK (global_x_be == 1024);
}

/* Test read_field throws error when accessing beyond blob bounds.  */

static void
test_read_field_bounds ()
{
  /* Create a blob that is too small.  */
  gdb::byte_vector small_blob (4, 0);

  try
    {
      /* simd_width is at offset 3, so a 4-byte blob should be enough
	 for that, but local_size_x is at a larger offset.  */
      READ_FIELD (uint32_t, small_blob, BFD_ENDIAN_LITTLE,
		  implicit_args_v0, local_size_x);
      SELF_CHECK (false);  /* Should not reach here.  */
    }
  catch (const gdb_exception_error &)
    {
      /* Expected.  */
      SELF_CHECK (true);
    }
}

/* Test get_simd_width accessor.  */

static void
test_get_simd_width_v0 ()
{
  gdb::byte_vector blob = create_test_blob_v0 (BFD_ENDIAN_LITTLE);

  uint8_t width = get_simd_width (nullptr, blob, BFD_ENDIAN_LITTLE);
  SELF_CHECK (width == 32);
}

/* Test get_simd_width throws for unknown version.  */

static void
test_get_simd_width_unknown_version ()
{
  gdb::byte_vector blob = create_test_blob_v0 (BFD_ENDIAN_LITTLE);

  /* Set version to an unknown value.  */
  blob[offsetof (implicit_args_v0, header.struct_version)] = 99;

  try
    {
      get_simd_width (nullptr, blob, BFD_ENDIAN_LITTLE);
      SELF_CHECK (false);  /* Should not reach here.  */
    }
  catch (const gdb_exception_error &)
    {
      /* Expected - unknown version.  */
      SELF_CHECK (true);
    }
}

/* Test get_local_size accessor.  */

static void
test_get_local_size_v0 ()
{
  gdb::byte_vector blob = create_test_blob_v0 (BFD_ENDIAN_LITTLE);

  std::array<uint32_t, 3> local_size = get_local_size (blob,
						       BFD_ENDIAN_LITTLE);
  SELF_CHECK (local_size[0] == 256);
  SELF_CHECK (local_size[1] == 4);
  SELF_CHECK (local_size[2] == 1);
}

/* Test get_global_size accessor.  */

static void
test_get_global_size_v0 ()
{
  gdb::byte_vector blob = create_test_blob_v0 (BFD_ENDIAN_LITTLE);

  std::array<uint64_t, 3> global_size = get_global_size (blob,
							 BFD_ENDIAN_LITTLE);
  SELF_CHECK (global_size[0] == 1024);
  SELF_CHECK (global_size[1] == 512);
  SELF_CHECK (global_size[2] == 2);
}

/* Test reading from a truncated blob.  */

static void
test_get_local_size_truncated ()
{
  /* Create a blob that is too small for local_size fields.  */
  gdb::byte_vector blob (8, 0);
  blob[offsetof (implicit_args_v0, header.struct_version)] = 0;

  try
    {
      get_local_size (blob, BFD_ENDIAN_LITTLE);

      /* Should not reach here.  */
      SELF_CHECK (false);  
    }
  catch (const gdb_exception_error &e)
    {
      SELF_CHECK (true);
    }
}

/* Create a valid V1 test blob with known values.  */

static gdb::byte_vector
create_test_blob_v1 (bfd_endian byte_order)
{
  gdb::byte_vector blob (sizeof (implicit_args_v1), 0);
  init_test_blob_common<implicit_args_v1> (blob, byte_order, 1);

  /* V1-specific: set group_count = {4, 128, 2} to match global/local.  */
  store_unsigned_integer (&blob[offsetof (implicit_args_v1, group_count_x)],
			  sizeof (uint32_t), byte_order, 4);
  store_unsigned_integer (&blob[offsetof (implicit_args_v1, group_count_y)],
			  sizeof (uint32_t), byte_order, 128);
  store_unsigned_integer (&blob[offsetof (implicit_args_v1, group_count_z)],
			  sizeof (uint32_t), byte_order, 2);

  return blob;
}

/* Test get_local_size accessor for V1.  */

static void
test_get_local_size_v1 ()
{
  gdb::byte_vector blob = create_test_blob_v1 (BFD_ENDIAN_LITTLE);

  std::array<uint32_t, 3> local_size = get_local_size (blob,
						       BFD_ENDIAN_LITTLE);
  SELF_CHECK ((local_size[0] == 256));
  SELF_CHECK ((local_size[1] == 4));
  SELF_CHECK ((local_size[2] == 1));
}

/* Test get_global_size accessor for V1.  */

static void
test_get_global_size_v1 ()
{
  gdb::byte_vector blob = create_test_blob_v1 (BFD_ENDIAN_LITTLE);

  std::array<uint64_t, 3> global_size = get_global_size (blob,
							 BFD_ENDIAN_LITTLE);
  SELF_CHECK (global_size[0] == 1024);
  SELF_CHECK (global_size[1] == 512);
  SELF_CHECK (global_size[2] == 2);
}
} /* namespace selftests.  */
#endif /* GDB_SELF_TEST.  */
} /* namespace intelgt_implicit_args.  */

static implicit_args_value_pair &
intelgt_implicit_args_find_value_pair (gdbarch *gdbarch, thread_info *tp)
{
  if (tp->is_unavailable ())
    error (_("Cannot read implicit arguments of unavailable thread."));

  const std::string key = intelgt_implicit_args::make_key (gdbarch, tp);

  std::unordered_map<std::string, implicit_args_value_pair>::iterator it
    = implicit_args_cache.find (key);

  /* If the implicit args were not yet read, try to read it.  This can happen
     if the ID is being evaluated in the BP condition, so the normal stop
     event has not yet occured.  */
  if (it == implicit_args_cache.end ())
    {
      intelgt_implicit_args::read_args (gdbarch, tp);
      it = implicit_args_cache.find (key);
      gdb_assert (it != implicit_args_cache.end ());
    }

  return it->second;
}

/* We clear the cached values every time the target is truly resumed,
   even if the stop was not shown to a user, e.g., after BP condition
   was not met.  */

static void
intelgt_on_target_resumed_internal (process_stratum_target *target,
				    ptid_t ptid)
{
  dprintf ("Clear implicit arguments cache.");
  implicit_args_cache.clear ();
}

/* Currently parsed and cached fields from zeinfo.  */

struct zeinfo
{
  struct kernel
  {
    struct mem_buffer
    {
      std::string type;
      std::string usage;
      uint32_t size;
    };

    std::string name;
    uint8_t simd_size;
    uint32_t grf_count;
    std::optional<uint32_t> offset_to_skip_per_thread_data_load;
    std::vector<mem_buffer> per_thread_memory_buffers;
  };

  std::unordered_map<std::string, zeinfo::kernel> kernels;
};

/* zeinfo cache with the key of the corresponding bfd.  */
std::unordered_map<bfd *, zeinfo> zeinfo_cache;

/* Compute kernel name out of the SECTION.  */

static std::optional<std::string>
intelgt_get_kernel_name (obj_section *section)
{
  if (section == nullptr
      || section->the_bfd_section == nullptr
      || section->the_bfd_section->name == nullptr)
    return {};

  const std::string name { section->the_bfd_section->name };
  const std::string text_prefix {".text."};
  if (name.size () <= text_prefix.size ()
      || name.compare (0, text_prefix.size (), text_prefix) != 0)
    return {};

  return name.substr (text_prefix.size ());
}

/* Return kernel zeinfo of a given PC.  */

static const zeinfo::kernel&
zeinfo_from_pc (gdbarch *gdbarch, CORE_ADDR pc)
{
  obj_section *section = find_pc_section (pc);
  if (section == nullptr)
    error (_("Cannot find section containing PC %s."),
	   paddress (gdbarch, pc));

  /* Try to access zeinfo.  */
  if (section->objfile == nullptr)
    error (_("Objfile is NULL for PC %s."), paddress (gdbarch, pc));

  bfd *abfd = section->objfile->obfd.get ();
  if (zeinfo_cache.find (abfd) == zeinfo_cache.end ())
    error (_("Cannot find zeinfo for PC %s."), paddress (gdbarch, pc));

  const std::optional<std::string> kernel_name
    = intelgt_get_kernel_name (section);
  if (!kernel_name.has_value ())
    error (_("Cannot get kernel name."));

  auto it = zeinfo_cache[abfd].kernels.find (*kernel_name);
  if (it == zeinfo_cache[abfd].kernels.end ())
    error (_("Cannot find zeinfo for kernel \"%s\"."),
	   kernel_name->c_str ());

  return it->second;
}

/* Get zeinfo for kernel currently processed by the thread TP.  */

static const zeinfo::kernel&
intelgt_get_kernel_zeinfo (gdbarch *gdbarch, thread_info *tp)
{
  regcache *regcache
    = get_thread_arch_regcache (tp->inf, tp->ptid, gdbarch);
  CORE_ADDR pc = regcache_read_pc (regcache);

  return zeinfo_from_pc (gdbarch, pc);
}

static std::string
intelgt_get_kernel_fingerprint (gdbarch *gdbarch, CORE_ADDR pc)
{
  const zeinfo::kernel &zeinfo_kernel = zeinfo_from_pc (gdbarch, pc);

  /* Build kernel identifier from mandatory zeinfo fields.

     NOTE: The kernel name should be unique and serve as a kernel
     identifier, but to be on the safe side, we append SIMD_SIZE and
     GRF_COUNT.  */
  std::stringstream sstream;
  sstream << zeinfo_kernel.name
	  << (uint32_t) zeinfo_kernel.simd_size
	  << zeinfo_kernel.grf_count;

  dprintf ("Kernel info: name = %s, simd_size = %u, grf_count = %u",
	   zeinfo_kernel.name.c_str (), zeinfo_kernel.simd_size,
	   zeinfo_kernel.grf_count);

  return sstream.str ();
}

static uint8_t
intelgt_get_hw_simd_width (gdbarch *gdbarch, thread_info *tp)
{
  try
    {
      const zeinfo::kernel &kernel = intelgt_get_kernel_zeinfo (gdbarch, tp);
      return kernel.simd_size;
    }
  catch (const gdb_exception_error &e)
    {
      /* We haven't found the section for PC or zeinfo is unavailable.
	 Roll back to implicit arguments.  This is a backup option, as
	 implicit arguments are cached on request and have to be updated
	 after every resume.  */
      dprintf ("Cannot access zeinfo (%s).  Try implicit arguments.",
	       e.what ());
      const implicit_args_value_pair &entry
	= intelgt_implicit_args_find_value_pair (gdbarch, tp);

      return intelgt_implicit_args::get_simd_width
	(gdbarch, entry.first, gdbarch_byte_order (gdbarch));
    }
}

#if defined (HAVE_LIBYAML_CPP)

namespace YAML
{
constexpr const char *error_prefix = "Error parsing .ze_info section:";
/* YAML decoder for zeinfo::kernel::mem_buffer.  */
template<>
struct convert<zeinfo::kernel::mem_buffer>
{
  static bool decode (const Node &node, zeinfo::kernel::mem_buffer &rhs)
  {
    /* Check the type and the required fields.  */
    if (!node.IsMap () || !node["size"] || !node["usage"] || !node["type"])
      {
	dprintf ("%s Mem buffer node is invalid or missing required fields.",
		 error_prefix);
	return false;
      }
    if (!node["size"].IsScalar () || !node["usage"].IsScalar ()
	|| !node["type"].IsScalar ())
      {
	dprintf ("%s Mem buffer required fields are not scalar.", error_prefix);
	return false;
      }
    rhs.size = node["size"].as<uint32_t> ();
    rhs.usage = node["usage"].as<std::string> ();
    rhs.type = node["type"].as<std::string> ();
    return true;
  }
};

/* YAML decoder for zeinfo::kernel.  */
template<>
struct convert<zeinfo::kernel> {
  static bool decode (const Node &kernel_node, zeinfo::kernel &rhs)
  {
    /* We expect a kernel to be a map with "name" and execution_env
       fields required.  */
    if (!kernel_node.IsMap ())
      {
	dprintf ("%s kernel node is not a map.", error_prefix);
	return false;
      }

    if (!kernel_node["name"] || !kernel_node["name"].IsScalar ())
      {
	dprintf ("%s kernel name is missing or invalid but required.",
		 error_prefix);
	return false;
      }
    rhs.name = kernel_node["name"].as<std::string> ();

    if (!kernel_node["execution_env"]
	|| !kernel_node["execution_env"].IsMap ())
      {
	dprintf ("%s execution_env for kernel \"%s\" is missing or "
		 "invalid but required.", error_prefix, rhs.name.c_str ());
	return false;
      }

    /* execution_env has to have a scalar simd_size.  */
    if (!kernel_node["execution_env"]["simd_size"]
	|| !kernel_node["execution_env"]["simd_size"].IsScalar ())
      {
	dprintf ("%s simd_size for kernel \"%s\" is missing or invalid "
		 "but required.", error_prefix, rhs.name.c_str ());
	return false;
      }

    /* If we parsed the simd_size as uint8_t, then the parser would parse it
       as "unsigned char", so we would get the value of ASCII symbol and not
       the numerical value.  E.g., for SIMD width 8 we would get 56, which
       is '8' and for SIMD width 16 we would get an error.  */
    rhs.simd_size = kernel_node["execution_env"]["simd_size"].as<uint32_t> ();

    /* execution_env has to have a scalar grf_count.  */
    if (!kernel_node["execution_env"]["grf_count"]
	|| !kernel_node["execution_env"]["grf_count"].IsScalar ())
      {
	dprintf ("%s grf_count for kernel \"%s\" is missing or invalid "
		 "but required.", error_prefix, rhs.name.c_str ());
	return false;
      }
    rhs.grf_count = kernel_node["execution_env"]["grf_count"].as<uint32_t> ();

    const char *offset_to_skip_name = "offset_to_skip_per_thread_data_load";
    if (!kernel_node["execution_env"][offset_to_skip_name]
	|| !kernel_node["execution_env"][offset_to_skip_name].IsScalar ())
      {
	dprintf ("%s \'%s\' for kernel \"%s\" is missing or invalid.",
		 error_prefix, offset_to_skip_name, rhs.name.c_str ());
      }
    else
      {
	rhs.offset_to_skip_per_thread_data_load
	  = kernel_node["execution_env"][offset_to_skip_name].as<uint32_t> ();
	dprintf ("Found \'%s\' for kernel \"%s\" in .ze_info: %d.",
		 offset_to_skip_name, rhs.name.c_str (),
		 *rhs.offset_to_skip_per_thread_data_load);
      }

    if (!kernel_node["per_thread_memory_buffers"]
	|| !kernel_node["per_thread_memory_buffers"].IsSequence ())
      {
	dprintf ("Warning parsing ze_info section: "
		 "per_thread_memory_buffers for kernel \"%s\" is missing "
		 "or invalid.", rhs.name.c_str ());
	/* Memory buffers are optional.  */
	return true;
      }

    for (int j = 0; j < kernel_node["per_thread_memory_buffers"].size (); j++)
      {
	using mem_buffer = zeinfo::kernel::mem_buffer;
	Node node = kernel_node["per_thread_memory_buffers"][j];
	try
	  {
	    rhs.per_thread_memory_buffers.push_back (node.as<mem_buffer> ());
	  }
	catch (const YAML::Exception &e)
	  {
	    dprintf ("%s mem buffer parsing failed: %s",
		     error_prefix, e.what ());
	    return false;
	  }
      }

    return true;
  }
};

/* YAML decoder for zeinfo.  */
template<>
struct convert<zeinfo>
{
  static bool decode (const Node &node, zeinfo &rhs)
  {
    /* Check the type and the required fields.  */
    if (!node.IsMap ())
      {
	dprintf ("%s invalid root node.", error_prefix);
	return false;
      }

    YAML::Node kernels = node["kernels"];
    if (!kernels || !kernels.IsSequence ())
      {
	dprintf ("%s kernels are missing or invalid, but required.",
		 error_prefix);
	return false;
      }

    for (int i = 0; i < kernels.size (); i++)
      {
	try
	  {
	    zeinfo::kernel kernel = kernels[i].as<zeinfo::kernel> ();
	    if (rhs.kernels.count (kernel.name) != 0)
	      {
		dprintf ("%s duplicated kernel name: %s",
			 error_prefix, kernel.name.c_str ());
		return false;
	      }

	    dprintf ("Parsed zeinfo for kernel \"%s\".", kernel.name.c_str ());
	    rhs.kernels.insert (std::make_pair (kernel.name,
						std::move (kernel)));
	  }
	catch (const YAML::Exception &e)
	  {
	    dprintf ("%s kernel parsing failed: %s", error_prefix, e.what ());
	    return false;
	  }
      }
    return true;
  }
};

} /* namespace YAML.  */

/* Read zeinfo if a kernel module was loaded.  */
static void
intelgt_on_solib_loaded (solib &kernel_so)
{
  bfd *abfd = kernel_so.abfd.get ();
  if (abfd == nullptr)
    return;

  gdb_assert (zeinfo_cache.count (abfd) == 0);
  const elf_backend_data *ebd = get_elf_backend_data (abfd);
  if (ebd == nullptr || ebd->elf_machine_code != EM_INTELGT)
    {
      /* Not a kernel binary.  */
      return;
    }

  asection *zeinfo_section = bfd_get_section_by_name (abfd, ".ze_info");
  if (zeinfo_section == nullptr)
    {
      dprintf (".ze_info section not found.");
      return;
    }

  gdb_byte *buf;
  /* We need the contents of the section only during the YAML parsing.
     We will free the BUF once the content is copied to a string.  */
  if (!bfd_malloc_and_get_section (abfd, zeinfo_section, &buf))
    {
      dprintf ("Error reading .ze_info section.");
      return;
    }

  bfd_size_type allocsz = bfd_get_section_alloc_size (abfd, zeinfo_section);
  std::string str (reinterpret_cast<const char *>(buf), allocsz);
  free (buf);

  try
    {
      YAML::Node node = YAML::Load (str);
      zeinfo_cache.insert ({abfd, node.as<zeinfo> ()});
      dprintf ("zeinfo for %s cached.", host_address_to_string (abfd));
    }
  catch (const YAML::Exception &e)
    {
      dprintf ("Error parsing .ze_info section: kernel parsing failed: %s",
	       e.what ());
      dprintf ("zeinfo for %s is not cached.", host_address_to_string (abfd));
    }
}

/* Clean the cached value of zeinfo for a kernel module, when
   it is unloaded.  */

static void
intelgt_on_solib_unloaded (program_space *pspace, const solib &kernel_so,
			   bool still_in_use, bool silent)
{
  if (still_in_use)
    return;

  bfd *abfd = kernel_so.abfd.get ();
  if (abfd == nullptr)
    return;

  const elf_backend_data *ebd = get_elf_backend_data (abfd);
  if (ebd == nullptr || ebd->elf_machine_code != EM_INTELGT)
    return;

  asection *zeinfo_section
    = bfd_get_section_by_name (abfd, ".ze_info");
  if (zeinfo_section == nullptr)
    return;

  zeinfo_cache.erase (abfd);
  dprintf ("zeinfo for %s cleared.", host_address_to_string (abfd));
}

#endif /* defined (HAVE_LIBYAML_CPP) */

static std::optional<uint32_t>
find_prologue_size_using_zeinfo (CORE_ADDR start_address)
{
  auto sec = find_pc_section (start_address);
  /* If the address doesn't point to the beginning of the kernel
     don't skip the prologue.  */
  if (sec == nullptr || start_address != sec->the_bfd_section->vma)
    return {};

  auto zeinfo_iter = zeinfo_cache.find (sec->the_bfd_section->owner);
  if (zeinfo_iter == zeinfo_cache.end ())
    {
      dprintf ("No entry in zeinfo_cache for \'%s\'.",
	       sec->the_bfd_section->name);
      return {};
    }

  const std::optional<std::string> kernel_name = intelgt_get_kernel_name (sec);
  if (!kernel_name.has_value ())
    return {};

  for (const auto &kernels_entry : zeinfo_iter->second.kernels)
    if (kernels_entry.first == *kernel_name)
      {
	auto pr_size = kernels_entry.second.offset_to_skip_per_thread_data_load;
	if (pr_size.has_value () && *pr_size > sec->the_bfd_section->size)
	  {
	    dprintf ("Error: prologue is larger than the kernel (%d vs %ld).",
		     *pr_size, sec->the_bfd_section->size);
	    return {};
	  }
	return pr_size;
      }

  return {};
}

/* Return workgroup coordinates of the specified thread TP.  */

static std::array<uint32_t, 3>
intelgt_thread_workgroup (struct gdbarch *gdbarch, thread_info *tp)
{
  std::string err_msg = _("Cannot read thread workgroup.");

  if (tp->is_unavailable ())
    error ("%s", err_msg.c_str ());

  std::array<uint32_t, 3> workgroup;

  regcache *regcache = get_thread_regcache (tp);
  intelgt_gdbarch_data *data = get_intelgt_gdbarch_data (gdbarch);

  uint32_t device_id = get_device_id (gdbarch);
  intelgt::xe_version device_version = intelgt::get_xe_version (device_id);

  switch (device_version)
    {
    case intelgt::XE_HP:
    case intelgt::XE_HPG:
    case intelgt::XE_HPC:
    case intelgt::XE2:
    case intelgt::XE3:
    case intelgt::XE3P_XPC:
      /* Workgroup coordinates are stored as { r0.1, r0.6, r0.7 }.  */
      intelgt_read_register_part (regcache, data->r0_regnum,
				  1 * sizeof (uint32_t), sizeof (uint32_t),
				  (gdb_byte *) &workgroup[0],
				  err_msg.c_str ());
      intelgt_read_register_part (regcache, data->r0_regnum,
				  6 * sizeof (uint32_t), sizeof (uint32_t),
				  (gdb_byte *) &workgroup[1],
				  err_msg.c_str ());
      intelgt_read_register_part (regcache, data->r0_regnum,
				  7 * sizeof (uint32_t), sizeof (uint32_t),
				  (gdb_byte *) &workgroup[2],
				  err_msg.c_str ());

      return workgroup;

     case intelgt::XE_INVALID:
      break;
    }

  error (_("Unexpected device id 0x%" PRIx32), device_id);
}

/* Tuple containing the reference to the local IDs raw blob,
   thread's TID, and the length of the flat local ID entry (vectorized).  */

using local_ids_data
  = std::tuple<const gdb::byte_vector&, uint8_t, unsigned int>;

/* Read the data required to compute local IDs of the thread TP.  */

static local_ids_data
intelgt_get_local_ids_data (gdbarch *gdbarch, thread_info *tp)
{
  std::string err_msg = _("Cannot read work item local ID.");
  if (tp->is_unavailable ())
    error (_("%s"), err_msg.c_str ());

  const implicit_args_value_pair &entry
    = intelgt_implicit_args_find_value_pair (gdbarch, tp);

  /* Check if local IDs are available.  The local ID table may be
     unavailable if the pointer was null or the memory was unreadable.  */
  if (entry.second.empty ())
    error (_("Local ID table not available."));

  uint8_t tid;
  regcache *regcache = get_thread_regcache (tp);
  intelgt_gdbarch_data *data = get_intelgt_gdbarch_data (gdbarch);

  uint32_t device_id = get_device_id (gdbarch);
  intelgt::xe_version device_version = intelgt::get_xe_version (device_id);

  switch (device_version)
    {
    case intelgt::XE_HP:
    case intelgt::XE_HPG:
    case intelgt::XE_HPC:
    case intelgt::XE2:
    case intelgt::XE3:
    case intelgt::XE3P_XPC:
      /* Index of thread TP within the local ID table, stored in r0.2[7:0].  */
      intelgt_read_register_part (regcache, data->r0_regnum,
				  2 * sizeof (uint32_t), sizeof (uint8_t),
				  (gdb_byte *) &tid, err_msg.c_str ());
      break;

    default:
      error (_("Unexpected device id 0x%" PRIx32), device_id);
    }

  const bfd_endian byte_order = gdbarch_byte_order (gdbarch);

  /* Local ID entry size.  */
  unsigned int simd_width
    = intelgt_implicit_args::get_simd_width (gdbarch, entry.first,
					     byte_order);
  unsigned int local_id_len
    = intelgt_implicit_args::local_id_entry_length (simd_width);
  gdb_assert (local_id_len % 3 == 0);

  return { entry.second, tid, local_id_len };
}

/* Compute the local ID coordinates within a workgroup for a given
   thread TP.  */

/* Decode a single uint16_t from the local ID blob at the given index.  */

static uint16_t
get_local_id_element (const gdb::byte_vector &blob, size_t index,
		      bfd_endian byte_order)
{
  size_t offset = index * sizeof (uint16_t);
  if (offset + sizeof (uint16_t) > blob.size ())
    error (_("Local ID index %zu is out of range [0-%zu]."),
	   index, blob.size ());
  return extract_unsigned_integer (blob.data () + offset,
				   sizeof (uint16_t), byte_order);
}

/* Return local ID coordinates {x, y, z} for a given base offset.  */

static std::array<uint32_t, 3>
get_local_id_coords (const gdb::byte_vector &blob, unsigned int base_offset,
		     unsigned int coord_len, bfd_endian byte_order)
{
  return {
    get_local_id_element (blob, base_offset + 0 * coord_len, byte_order),
    get_local_id_element (blob, base_offset + 1 * coord_len, byte_order),
    get_local_id_element (blob, base_offset + 2 * coord_len, byte_order)
  };
}

static std::array<uint32_t, 3>
intelgt_current_workitem_local_id (gdbarch *gdbarch, thread_info *tp)
{
  const local_ids_data lid_data = intelgt_get_local_ids_data (gdbarch, tp);
  const gdb::byte_vector &local_ids_blob = std::get<0> (lid_data);
  const uint8_t tid = std::get<1> (lid_data);
  const unsigned int id_len = std::get<2> (lid_data);
  const bfd_endian byte_order = gdbarch_byte_order (gdbarch);

  const int lane = tp->current_simd_lane ();
  const unsigned int tid_lane_offset = tid * id_len + lane;
  const unsigned int coord_len = id_len / 3;

  return get_local_id_coords (local_ids_blob, tid_lane_offset,
			      coord_len, byte_order);
}

/* Compute the local ID coordinates within a workgroup for a given
   thread TP.  */

static std::vector<std::array<uint32_t, 3>>
intelgt_all_workitem_local_ids (gdbarch *gdbarch, thread_info *tp)
{
  const local_ids_data lid_data = intelgt_get_local_ids_data (gdbarch, tp);
  const gdb::byte_vector &local_ids_blob = std::get<0> (lid_data);
  const uint8_t tid = std::get<1> (lid_data);
  const unsigned int id_len = std::get<2> (lid_data);
  const bfd_endian byte_order = gdbarch_byte_order (gdbarch);

  const unsigned int tid_offset = tid * id_len;
  const unsigned int coord_len = id_len / 3;

  const lanes_mask_t dispatch_mask = intelgt_dispatch_mask (gdbarch, tp);
  std::vector<std::array<uint32_t, 3>> lids;
  lids.reserve (std::bitset<32> (dispatch_mask).count ());

  /* Collect ids for existing lanes.  We use the dispatch mask here so we do
     not include IDs which do not exist, if the thread processes less
     work-items than its SIMD width.  */
  foreach_lane (dispatch_mask, [&] (int lane)
    {
      const unsigned int base = tid_offset + lane;
      lids.emplace_back (std::array<uint32_t, 3>{
	get_local_id_element (local_ids_blob, base + 0 * coord_len, byte_order),
	get_local_id_element (local_ids_blob, base + 1 * coord_len, byte_order),
	get_local_id_element (local_ids_blob, base + 2 * coord_len, byte_order)
      });
      return true;
    });

  return lids;
}

/* Compute the global ID coordinates for a given thread TP.  */

static std::array<uint64_t, 3>
intelgt_current_workitem_global_id (gdbarch *gdbarch, thread_info *tp)
{
  if (tp->is_unavailable ())
    error (_("Cannot read work item global ID of unavailable thread."));

  std::array<uint32_t, 3> local_id
    = intelgt_current_workitem_local_id (gdbarch, tp);
  std::array<uint32_t, 3> group = intelgt_thread_workgroup (gdbarch, tp);
  const implicit_args_value_pair &entry
    = intelgt_implicit_args_find_value_pair (gdbarch, tp);

  std::array<uint32_t, 3> local_size;
  try
    {
      local_size
	= intelgt_implicit_args::get_local_size (entry.first,
						 gdbarch_byte_order (gdbarch));
    }
  catch (const gdb_exception_error &e)
    {
      error (_ ("Global ID not available."));
    }

  std::array<uint64_t, 3> global_id;
  global_id[0] = group[0] * local_size[0] + local_id[0];
  global_id[1] = group[1] * local_size[1] + local_id[1];
  global_id[2] = group[2] * local_size[2] + local_id[2];

  return global_id;
}

static std::array<uint32_t, 3>
intelgt_workitem_local_size (gdbarch *gdbarch, thread_info *tp)
{
  if (tp->is_unavailable ())
    error (_("Cannot read local size of unavailable thread."));

  const implicit_args_value_pair &entry
    = intelgt_implicit_args_find_value_pair (gdbarch, tp);

  std::array<uint32_t, 3> local_size;
  try
    {
      local_size
	= intelgt_implicit_args::get_local_size (entry.first,
						 gdbarch_byte_order (gdbarch));
    }
  catch (const gdb_exception_error &e)
    {
      error (_ ("Local size not available in implicit arguments."));
    }

  return local_size;
}

static std::array<uint64_t, 3>
intelgt_workitem_global_size (gdbarch *gdbarch, thread_info *tp)
{
  if (tp->is_unavailable ())
    error (_("Cannot read global size of unavailable thread."));

  const implicit_args_value_pair &entry
    = intelgt_implicit_args_find_value_pair (gdbarch, tp);

  std::array<uint64_t, 3> global_size;
  try
    {
      global_size = intelgt_implicit_args::get_global_size (
	entry.first, gdbarch_byte_order (gdbarch));
    }
  catch (const gdb_exception_error &e)
    {
      error (_("Global size not available in implicit arguments."));
    }

  return global_size;
}

/* Compute the kernel instance identifier for a given thread TP.  */

static value *
intelgt_kernel_instance_id (gdbarch *gdbarch, thread_info *tp)
{
  if (tp->is_unavailable ())
    error (_("Cannot read kernel instance id of unavailable thread %s."),
	   print_thread_id (tp));

  value *retval = nullptr;
  const struct builtin_type *bt = builtin_type (gdbarch);

  /* We use the address of the implicit arguments as identifier.  The
     implicit arguments are heap allocated by UMD per kernel submission.
     Reusage of the same address is possible but not problematic as long
     as the implicit arguments data structure is not shared between
     simultaneously running kernels.  */
  CORE_ADDR address = intelgt_implicit_args::get_address (gdbarch, tp);
  retval = value_from_pointer (bt->builtin_data_ptr, address);

  gdb_assert (retval != nullptr);
  return retval;
}

/* Implement the "update_architecture" gdbarch method.  */

static gdbarch *
intelgt_update_architecture (gdbarch *gdbarch, const target_desc *tdesc)
{
  gdbarch_info info;

  info.bfd_arch_info = bfd_lookup_arch (bfd_arch_intelgt, bfd_mach_intelgt);
  info.target_desc = tdesc;

  return gdbarch_find_by_info (info);
}

/* Return Intelgt siginfo type.  */

static type *
intelgt_get_siginfo_type (gdbarch *gdbarch)
{
  type_allocator alloc (gdbarch);
  intelgt_gdbarch_data *intelgt_gdbarch_data
    = get_intelgt_gdbarch_data (gdbarch);
  if (intelgt_gdbarch_data->siginfo_type != NULL)
    return intelgt_gdbarch_data->siginfo_type;

  type *int_type = init_integer_type (alloc, gdbarch_int_bit (gdbarch),
				      0, "int");
  type *long_type = init_integer_type (alloc, gdbarch_long_bit (gdbarch),
				       0, "long");
  type *short_type = init_integer_type (alloc, gdbarch_short_bit (gdbarch),
					0, "short");
  type *void_ptr_type
    = lookup_pointer_type (builtin_type (gdbarch)->builtin_void);

  type *sigfault_type = arch_composite_type (gdbarch, NULL, TYPE_CODE_STRUCT);
  sigfault_type->set_name (xstrdup ("_sigfault"));
  append_composite_type_field (sigfault_type, "si_addr", void_ptr_type);
  append_composite_type_field (sigfault_type, "_addr_lsb", short_type);

  /* struct siginfo.  */
  type *siginfo_type = arch_composite_type (gdbarch, NULL, TYPE_CODE_STRUCT);
  siginfo_type->set_name (xstrdup ("siginfo"));
  append_composite_type_field (siginfo_type, "si_signo", int_type);
  append_composite_type_field (siginfo_type, "si_errno", int_type);
  append_composite_type_field (siginfo_type, "si_code", int_type);
  append_composite_type_field_aligned (siginfo_type,
				       "_sigfault", sigfault_type,
				       long_type->length ());

  intelgt_gdbarch_data->siginfo_type = siginfo_type;

  return siginfo_type;
}

/* Read siginfo data from the core, if possible.  Returns -1 on
   failure.  Otherwise, returns the number of bytes read.  READBUF,
   OFFSET, and LEN are all as specified by the to_xfer_partial
   interface.  */

static LONGEST
intelgt_core_xfer_siginfo (gdbarch *gdbarch, struct bfd &cbfd,
			   gdb_byte *readbuf, ULONGEST offset, ULONGEST len)
{
  if (inferior_ptid == null_ptid)
    return -1;

  thread_section_name section_name (".note.linuxcore.siginfo", inferior_ptid);
  asection *section
    = bfd_get_section_by_name (&cbfd, section_name.c_str ());
  if (section == nullptr)
    return -1;

  if (!bfd_get_section_contents (&cbfd, section, readbuf, offset, len))
    return -1;

  return len;
}

/* Return true if the instruction is a branch instruction.  */

static bool
is_branch (const gdb_byte inst[], uint32_t device_id)
{
  intelgt::xe_version device_version = intelgt::get_xe_version (device_id);
  switch (device_version)
    {
    case intelgt::XE_HP:
    case intelgt::XE_HPG:
    case intelgt::XE_HPC:
    case intelgt::XE2:
    case intelgt::XE3:
    case intelgt::XE3P_XPC:
      {
	/* Check the opcode.  */
	switch (inst[0] & 0x7f)
	  {
	  case 0x21: /* BRANCHD.  */
	  case 0x23: /* BRANCHC.  */
	  case 0x2e: /* GOTO.  */
	    return true;

	  default:
	    return false;
	  }
      }
    }
  error (_("Unsupported device id 0x%" PRIx32), device_id);
}

/* Return true if the instruction is atomic.  */

static bool
is_atomic (const gdb_byte inst[], uint32_t device_id)
{
  intelgt::xe_version device_version = intelgt::get_xe_version (device_id);
  switch (device_version)
    {
    case intelgt::XE_HP:
    case intelgt::XE_HPG:
    case intelgt::XE_HPC:
    case intelgt::XE2:
    case intelgt::XE3:
    case intelgt::XE3P_XPC:
      {
	/* For instructions with CompactCtrl clear, we can check AtomicCtrl.  */
	if ((inst[3] & 0x20) == 0)
	  {
	    /* Some instructions are not treated as atomic.  */
	    switch (inst[0] & 0x7f)
	      {
	      case 0x33: /* sendg */
	      case 0x34: /* sendgc */
	      case 0x35: /* sendgx */
	      case 0x36: /* sendgxc */
		return false;
	      }

	    return (inst[4] & 0x1) != 0;
	  }

	/* For compacted instructions, we need to check the opcode.  */
	switch (inst[0] & 0x7f)
	  {
	  case 0x59: /* DPAS.  */
	  case 0x5a: /* DPASW.  */
	    {
	      /* The 0x5A opcode is not used on XE2 platforms.  */
	      if ((inst[0] & 0x7f) == 0x5a && device_version == intelgt::XE2)
		return false;

	      /* For DPAS, the DPAS Control Index determines which flavors are
		 atomic.  */
	      switch (inst[2] & 0x3c)
		{
		case 0x10:
		case 0x14:
		case 0x28:
		case 0x3c:
		  return false;

		default:
		  return true;
		}
	    }

	  default:
	    return false;
	  }
      }
    }
  error (_("Unsupported device id 0x%" PRIx32), device_id);
}

/* If we are setting a breakpoint within an atomic sequence, we are required to
   skip the entire sequence.

   AtomicCtrl affects scheduling of the next instruction, so an atomic
   sequence starts after the first instruction with AtomicCtrl and ends
   after the first instruction without AtomicCtrl.  */

static CORE_ADDR
intelgt_adjust_breakpoint_address (gdbarch *gdbarch, CORE_ADDR bpaddr)
{
  /* Find a block containing BPADDR.  */
  CORE_ADDR start = 0ull, end = 0ull;
  const block *bl = block_for_pc (bpaddr);
  if (bl != nullptr)
    {
      start = bl->start ();
      end = bl->end ();
    }
  else
    {
      /* We are not able to find the corresponding block, fallback to use
	 a more broad approach.  */
      bool found = find_function_entry_range_from_pc (bpaddr, nullptr,
						      &start, &end);
      /* Do not adjust the bp address if we are not able to find a surrounding
	 function.  We need to handle this gracefully because of the scratch
	 memory, which is used to insert breakpoints during an inferior call.
	 The scratch memory does not belong to any sections.  */
      if (!found)
	{
	  dprintf ("Cannot find an enclosing function: Addr %s",
		   paddress (gdbarch, bpaddr));
	  return bpaddr;
	}
    }
  gdb_assert (bpaddr >= start && bpaddr < end);

  /* An atomic sequence would not span a branch or call so the first
     instruction of a block or function are not inside an atomic sequence,
     and we can safely place a breakpoint there.  */
  if (bpaddr == start)
    return bpaddr;

  std::vector<gdb_byte> inst_block (end - start, 0);
  int err = target_read_memory (start, inst_block.data (), inst_block.size ());
  if (err != 0)
      error (_("Cannot read instructions block at %s"),
	     paddress (gdbarch, start));

  CORE_ADDR addr = start;
  bool inside_atomic_region = false;
  uint32_t device_id = get_device_id (current_inferior ());
  while (addr <= end)
    {
      if ((bpaddr <= addr) && !inside_atomic_region)
	return addr;

      const gdb_byte *inst = &inst_block[addr - start];
      if (inside_atomic_region && is_branch (inst, device_id))
	error (_("Unexpected branch in atomic sequence"));

      /* The AtomicCtrl affects the next instruction.  */
      inside_atomic_region = is_atomic (inst, device_id);

      addr += intelgt::inst_length (&inst_block[addr - start], device_id);
    }

  error (_("Couldn't adjust breakpoint to skip atomic region at %s"),
	 paddress (gdbarch, bpaddr));
}

/* Returns whether the thread needs to perform an out-of-line step.

   When single-stepping through an atomic sequence, it is necessary to execute
   a displaced step with the atomic controls cleared in the copy.  Clearing the
   atomic controls enables thread switching and ensures that the instruction's
   result is written back to GRFs.  This adjustment should be done in the copy
   to avoid interrupting the execution flow of other threads.  */

static bool
intelgt_needs_displaced_step (gdbarch *gdbarch, thread_info *thread,
			      CORE_ADDR pc)
{
  std::array<gdb_byte, intelgt::MAX_INST_LENGTH> inst {};
  int err = target_read_memory (pc, inst.data (), inst.size ());
  if (err != 0)
    error (_("Cannot read instruction at %s"), paddress (gdbarch, pc));

  return is_atomic (inst.data (), get_device_id (thread->inf));
}

/* Intelgt closure structure for displaced stepping.  */

struct intelgt_displaced_step_copy_insn_closure
  : public displaced_step_copy_insn_closure
{
  intelgt_displaced_step_copy_insn_closure (int inst_len)
    : inst_buf (inst_len, 0)
  {}

  /* Original instruction data.  */
  gdb::byte_vector inst_buf;
};

static std::optional<CORE_ADDR>
intelgt_lane_re_enable_pc (gdbarch *gdbarch, thread_info *th, int lane)
{
  gdb_assert (lane >= 0);

  uint32_t device_id = get_device_id (th->inf);
  intelgt::xe_version device_version = intelgt::get_xe_version (device_id);
  switch (device_version)
    {
    case intelgt::XE_HP:
    case intelgt::XE_HPG:
    case intelgt::XE_HPC:
      return {};

    case intelgt::XE2:
    case intelgt::XE3:
    case intelgt::XE3P_XPC:
      {
	gdb_assert (lane < 32);

	/* Re-enable PC can be derived from FC registers.
	   From FC0 (or FC1) we read the tag IP of the given LANE, which
	   is located at FC0.<LANE>[28:0] (or FC1.<LANE % 16>[28:0]
	   if LANE > 15), then adjust it with ISABASE or DBG0.2 depending on
	   whether heapless mode is enabled.  */
	intelgt_gdbarch_data *data = get_intelgt_gdbarch_data (gdbarch);
	int fc_regnum = (lane < 16) ? data->fc0_regnum : data->fc1_regnum;
	if (fc_regnum == -1)
	  return {};

	uint32_t tag_ip = 0x0;
	regcache *regcache = get_thread_regcache (th);
	const char *error_msg = _("Cannot compute re-enable PC");
	intelgt_read_register_part (regcache, fc_regnum,
				    (lane % 16) * sizeof (uint32_t),
				    sizeof (uint32_t),
				    (gdb_byte *) &tag_ip,
				    error_msg);

	CORE_ADDR addr_base = 0x0;
	if (is_heapless (regcache))
	  {
	    uint32_t dbg0_2 = 0u;
	    intelgt_read_register_part (regcache, data->dbg0_regnum,
					2 * sizeof (uint32_t),
					sizeof (uint32_t),
					(gdb_byte *) &dbg0_2, error_msg);
	    addr_base = ((CORE_ADDR) dbg0_2) << 32;
	  }
	else
	  addr_base = intelgt_get_isabase (regcache);

	CORE_ADDR re_enable_pc = addr_base + (CORE_ADDR) (tag_ip << 3);

	/* Typically, this points to the join instruction, where all lanes
	   are inactive, but that's okay!  In infrun we would keep going
	   one more step, and the lane will become active.  */

	dprintf ("Re-enable PC for thread %s lane %d is %s",
		 print_thread_id (th), lane,
		 paddress (gdbarch, re_enable_pc));

	return re_enable_pc;
      }

    case intelgt::XE_INVALID:
      break;
    }

  error (_("Unsupported device id 0x%" PRIx32), device_id);
}

/* Implementation of gdbarch_displaced_step_prepare.  */

static displaced_step_prepare_status
intelgt_displaced_step_prepare (gdbarch *arch, thread_info *thread,
				CORE_ADDR &displaced_pc)
{
  try
    {
      /* Prepare a buffer in the scratch area for an out-of-line step.  */
      intelgt_inferior_data *inf_data = get_intelgt_inferior_data (thread->inf);
      if (!inf_data->disp_step_buf.has_value ())
	{
	  target_memory_allocator *scratch_area = get_scratch_area (arch);

	  CORE_ADDR disp_step_buf_addr
	    = scratch_area->alloc (intelgt::MAX_INST_LENGTH);

	  inf_data->disp_step_buf.emplace (disp_step_buf_addr);
	}

      return inf_data->disp_step_buf->prepare (thread, displaced_pc);
    }
  catch (const gdb_exception_error &e)
    {
      warning (_("Failed to prepare for a displaced step: %s."), e.what ());
      return DISPLACED_STEP_PREPARE_STATUS_CANT;
    }
}

static displaced_step_copy_insn_closure_up
intelgt_displaced_step_copy_insn (gdbarch *gdbarch, CORE_ADDR from,
				  CORE_ADDR to, regcache *regs)
{
  std::array<gdb_byte, intelgt::MAX_INST_LENGTH> inst {};
  if (target_read_memory (from, inst.data (), inst.size ()) != 0)
    error (_("Cannot read instruction at %s"), paddress (gdbarch, from));

  uint32_t device_id = get_device_id (current_inferior ());
  uint32_t inst_len = intelgt::inst_length (inst.data (), device_id);
  /* Copy the original instruction.  */
  std::unique_ptr<intelgt_displaced_step_copy_insn_closure>
    closure (new intelgt_displaced_step_copy_insn_closure (inst_len));
  memcpy (closure->inst_buf.data (), inst.data (), inst_len);

  intelgt::xe_version device_version = intelgt::get_xe_version (device_id);
  switch (device_version)
    {
    case intelgt::XE_HP:
    case intelgt::XE_HPG:
    case intelgt::XE_HPC:
    case intelgt::XE2:
    case intelgt::XE3:
    case intelgt::XE3P_XPC:
      {
	if (!is_atomic (inst.data (), device_id))
	  break;

	/* Check if the instruction is compact.  */
	if ((inst[3] & 0x20) != 0)
	  {
	    /* For compacted instructions, we need to check the opcode.  */
	    switch (inst[0] & 0x7f)
	      {
	      case 0x59: /* DPAS.  */
	      case 0x5a: /* DPASW.  */
		{
		  /* For DPAS, the DPAS Control Index determines which flavors
		     are atomic, and it is used to transform the instruction to
		     be non-atomic.  */
		  switch (inst[2] & 0x3c)
		    {
		    case 0x0:
		      inst[2] = (inst[2] & ~0x3c) | 0x10;
		      break;
		    case 0xc:
		      inst[2] = (inst[2] & ~0x3c) | 0x14;
		      break;
		    case 0x18:
		      inst[2] = (inst[2] & ~0x3c) | 0x28;
		      break;
		    case 0x2c:
		      inst[2] = (inst[2] & ~0x3c) | 0x3c;
		      break;

		    default:
		      error (_("Cannot transform atomic instruction: "
			       "Opcode 0x%x, DpasControlIndex3 0x%x."),
			     (inst[0] & 0x7f),  (inst[2] & 0x3c));
		    }
		  break;
		}

	      default:
		error (_("Unsupported compact atomic opcode 0x%x"),
		       inst[0] & 0x7f);
	      }
	    break;
	  }

	/* For non-compact instructions, clear AtomicCtrl.  */
	inst[4] &= ~0x1;

	/* Early break if FwdCtrl is clear.  */
	if ((inst[4] & 0x2) == 0)
	  break;

	/* Clear FwdCtrl.  */
	inst[4] &= ~0x2;

	/* Add a default SBID for forward instructions if none is used.  This
	   allows the system routine to wait for the GRF write-back.  */
	switch (device_version)
	  {
	  case intelgt::XE_HP:
	  case intelgt::XE_HPG:
	    if (!(inst[1] & 0x80) /* DualInfo.  */
		&& !((inst[1] & 0x70) == 0x40) /* SingleInfo.  */)
	      inst[1] |= 0x40;
	    break;

	  case intelgt::XE_HPC:
	  case intelgt::XE2:
	  case intelgt::XE3:
	  case intelgt::XE3P_XPC:
	    if (!((inst[2] & 0x3) == 0x1) /* DualInfo.  */
		&& !(((inst[2] & 0x3) == 0) /* SingleInfo.  */
		     && ((inst[1] & 0xe0) == 0xc0)))
	      inst[1] |= 0xc0;
	    break;

	  default:
	    /* We already have a device switch above, it should not be
	       possible to end up here.  */
	    gdb_assert_not_reached ("Unsupported device id 0x%" PRIx32,
				    device_id);
	  }
      }
      break;

    case intelgt::XE_INVALID:
      error (_("Unsupported device id 0x%" PRIx32), device_id);
    }

  /* Write the modified instruction to the TO address.  */
  if (target_write_memory (to, inst.data (), inst_len) != 0)
    error (_("Target failed to copy instruction from %s to %s"),
	   paddress (gdbarch, from), paddress (gdbarch, to));

  displaced_debug_printf ("%s->%s: %s",
			  paddress (gdbarch, from), paddress (gdbarch, to),
			  bytes_to_string (inst.data (), inst_len).c_str ());

  return closure;
}

/* Intelgt implementation of 'displaced_step_finish'.  */

static displaced_step_finish_status
intelgt_displaced_step_finish (gdbarch *arch, thread_info *thread,
			       const target_waitstatus &status)
{
  intelgt_inferior_data *inf_data = get_intelgt_inferior_data (thread->inf);
  gdb_assert (inf_data->disp_step_buf.has_value ());

  return inf_data->disp_step_buf->finish (arch, thread, status);
}

/* Fix up the state of registers and memory after having single-stepped
   a displaced instruction.  */

static void
intelgt_displaced_step_fixup (gdbarch *gdbarch,
			      displaced_step_copy_insn_closure *_closure,
			      CORE_ADDR from, CORE_ADDR to, regcache *regs,
			      bool completed_p)
{
  CORE_ADDR stop_pc = intelgt_read_pc (regs);
  CORE_ADDR pc = from;
  if (!completed_p)
    warning (_("Unsuccessful displaced stepping: Restoring PC %s"),
	     paddress (gdbarch, pc));
  else
    pc += stop_pc - to;

  intelgt_write_pc (regs, pc);
  displaced_debug_printf ("Restored PC to %s", paddress (gdbarch, pc));
}

static bool
intelgt_displaced_step_hw_singlestep (gdbarch *gdbarch)
{
  return true;
}

/* Intelgt implementation for software_single_step.  We use a software single
   step when we are stepping over an atomic instruction that cannot be turned
   into non-atomic.  In this case, we step using breakpoints.  */

static std::vector<CORE_ADDR>
intelgt_get_next_pcs (regcache *regcache)
{
  gdbarch *gdbarch = regcache->arch ();
  CORE_ADDR pc = regcache_read_pc (regcache);

  std::array<gdb_byte, intelgt::MAX_INST_LENGTH> inst;
  if (target_read_memory (pc, inst.data (), inst.size ()) != 0)
    error (_("Cannot read instruction at %s"), paddress (gdbarch, pc));

  /* Favor hardware single-stepping over software stepping.

     When implementing this arch method, GDB would favor software
     single-stepping stepping, even though hardware stepping is supported.
     We need this only as a fall-back when displaced stepping is needed for
     atomic sequences.  Returning an empty vector would allow GDB to proceed
     with a hardware single step.  */
  uint32_t device_id = get_device_id (current_inferior ());
  if (!is_atomic (inst.data (), device_id))
    return {};

  if (is_branch (inst.data (), device_id))
    error (_("Abort stepping: Unexpected branch instruction at %s"),
	   paddress (gdbarch, pc));

  CORE_ADDR next_pc = pc + intelgt::inst_length (inst.data (), device_id);

  /* Skip the atomic sequence.  */
  CORE_ADDR bpaddr = intelgt_adjust_breakpoint_address (gdbarch, next_pc);
  if (next_pc != bpaddr)
    warning (_("Stepping over instruction at %s is not possible. "
	       "Adjusting address to %s."),
	     paddress (gdbarch, pc), paddress (gdbarch, next_pc));

  return {bpaddr};
}

/* Intelgt implementation of 'report_signal_info'.  */

static void
intelgt_report_signal_info (gdbarch *gdbarch, ui_out *uiout, gdb_signal sig)
{
  switch (sig)
    {
    case GDB_SIGNAL_SEGV:
    case GDB_SIGNAL_ILL:
      uiout->text (_("\n"));
      uiout->text (_("Warning: The location reported for the signal may be "
		     "inaccurate"));
      break;
    }
}

/* Bit position for sign extension.  */
constexpr int INTELGT_PPGTT_MSB = 56;
/* Bits 63-57 set to 1 for sign extension.  */
constexpr CORE_ADDR INTELGT_CANONICAL_UPPER_BITS
  = (CORE_ADDR)0xFE00000000000000ULL;
/* Bits 56-0 mask (clears bits 63-57).  */
constexpr CORE_ADDR INTELGT_CANONICAL_LOWER_MASK
  = (CORE_ADDR)0x01FFFFFFFFFFFFFFULL;

/* Normalize Intelgt GPU addresses to canonical form.

   Canonical form requires sign-extending from bit 56: if bit 56 is set,
   bits 63-57 must all be 1; if clear, bits 63-57 must all be 0.

   Corefiles generated by corefilegen-gpu use canonical addresses in
   PT_LOAD segments, but register values may contain non-canonical forms.
   This function ensures address lookups work correctly by normalizing to
   canonical form.  */

static CORE_ADDR
intelgt_remove_non_address_bits_memory (gdbarch *gdbarch, CORE_ADDR addr)
{
  /* Only required for corefiles.  */
  if (!current_program_space->core_bfd ())
    return addr;

  /* Sign-extend from bit 56: if set, fill bits 63-57 with 1s; else clear
     them.  */
  return ((addr & ((CORE_ADDR)1 << INTELGT_PPGTT_MSB))
	  ? (addr | INTELGT_CANONICAL_UPPER_BITS)
	  : (addr & INTELGT_CANONICAL_LOWER_MASK));
}

/* Read the 'framedesc' user register, a structured alias
   of the actual GRF.  */

static value *
intelgt_value_of_framedesc_user_reg (const frame_info_ptr &frame,
				     const void *baton)
{
  gdbarch *arch = get_frame_arch (frame);
  intelgt_gdbarch_data *data = get_intelgt_gdbarch_data (arch);
  regcache *regcache = get_thread_regcache (inferior_thread ());
  type *frame_type = data->get_framedesc_type (regcache);
  int grf_num = data->framedesc_base_regnum ();
  int grf_size = register_size (arch, grf_num);
  int framedesc_size = frame_type->length ();
  gdb_assert (framedesc_size <= grf_size);

  value *grf
    = value_of_register (grf_num, get_next_frame_sentinel_okay (frame));
  value *result = value::allocate (frame_type);
  grf->contents_copy (result, 0, 0, framedesc_size);
  return result;
}

/* Pagefaults are reported imprecisely.  */

static bool
intelgt_imprecise_pagefault_reporting ()
{
  return true;
}

/* Architecture initialization.  */

static gdbarch *
intelgt_gdbarch_init (gdbarch_info info, gdbarch_list *arches)
{
  /* If there is already a candidate, use it.  */
  arches = gdbarch_list_lookup_by_info (arches, &info);
  if (arches != nullptr)
    return arches->gdbarch;

  const target_desc *tdesc = info.target_desc;
  gdbarch *gdbarch = gdbarch_alloc (&info, nullptr);
  intelgt_gdbarch_data *data = get_intelgt_gdbarch_data (gdbarch);

#if defined (HAVE_LIBIGA64)
  iga_gen_t iga_version = IGA_GEN_INVALID;

  if (tdesc != nullptr)
    {
      const tdesc_device *device_info = tdesc_device_info (tdesc);
      if (!(device_info->vendor_id.has_value ()
	    && device_info->target_id.has_value ()))
	{
	  warning (_("\
Device vendor id and target id not found in intelgt target description."));
	  gdbarch_free (gdbarch);
	  return nullptr;
	}

      uint32_t vendor_id = *device_info->vendor_id;
      uint32_t device_id = *device_info->target_id;
      if (vendor_id != 0x8086)
	{
	  warning (_("Device not recognized: vendor id=0x%04x,"
		     " device id=0x%04x"), vendor_id, device_id);
	  gdbarch_free (gdbarch);
	  return nullptr;
	}

      iga_version = (iga_gen_t) intelgt::get_xe_version (device_id);
      if (iga_version == IGA_GEN_INVALID)
	warning (_("Intel GT device id is unrecognized: ID 0x%04x"),
		 device_id);
    }

  /* Take the best guess in case IGA_VERSION is still invalid.  */
  if (iga_version == IGA_GEN_INVALID)
    iga_version = IGA_XE_HPC;

  const iga_context_options_t options = IGA_CONTEXT_OPTIONS_INIT (iga_version);
  if (iga_context_create (&options, &data->iga_ctx) != IGA_SUCCESS)
    {
      warning (_("Intel GT disassembler context could not be created"));
      data->iga_ctx = nullptr;
    }

#endif

  /* Initialize register info.  */
  set_gdbarch_num_regs (gdbarch, 0);
  set_gdbarch_register_name (gdbarch, tdesc_register_name);

  /* Populate gdbarch fields.  */
  set_gdbarch_addr_bit (gdbarch, 64);
  set_gdbarch_ptr_bit (gdbarch, 64);
  set_gdbarch_long_bit (gdbarch, 64);
  set_gdbarch_char_signed (gdbarch, 1);
  set_gdbarch_wchar_signed (gdbarch, 1);

  if (tdesc_has_registers (tdesc))
    {
      uint32_t device_id = get_device_id (gdbarch);
      intelgt::xe_version device_version = intelgt::get_xe_version (device_id);

      tdesc_arch_data_up tdesc_data = tdesc_data_alloc ();

      /* First assign register numbers to all registers.  The
	 callback function will record any relevant metadata
	 about it in the intelgt_gdbarch_data instance to be
	 inspected after.  */

      tdesc_use_registers (gdbarch, tdesc, std::move (tdesc_data),
			   intelgt_unknown_register_cb);

      const struct builtin_type *bt = builtin_type (gdbarch);

      auto check_legacy_registers = [data] ()
	{
	  /* Check that debugger mandatory registers are available.  */
	  if (data->ce_regnum == -1)
	    error (_("Debugging requires $ce provided by the target"));
	  if (data->retval_regnum == -1)
	    error (_("Debugging requires return value register to be provided "
		     "by the target"));
	  if (data->cr0_regnum == -1)
	    error (_("Debugging requires control register to be provided by "
		     "the target"));
	  if (data->sr0_regnum == -1)
	    error (_("Debugging requires state register to be provided by "
		     "the target"));
	};

      switch (device_version)
	{
	case intelgt::XE_HP:
	case intelgt::XE_HPG:
	case intelgt::XE_HPC:
	case intelgt::XE2:
	case intelgt::XE3:
	  check_legacy_registers ();

	  /* Add the 'framedesc' register as a structured user register.  */
	  user_reg_add (gdbarch, "framedesc",
			intelgt_value_of_framedesc_user_reg, nullptr);

	  /* Unconditionally enabled pseudo-registers:  */
	  data->enabled_pseudo_regs.push_back ({"ip", data->cr0_regnum,
						8 /* Raw offset.  */,
						bt->builtin_uint32});
	  break;

	case intelgt::XE3P_XPC:
	  check_legacy_registers ();

	  if (data->mf0_regnum == -1)
	    error (_("Debugging requires $mf0 provided by the target"));
	  user_reg_add (gdbarch, "framedesc",
			intelgt_value_of_framedesc_user_reg, nullptr);
	  data->enabled_pseudo_regs.push_back ({"ip", data->cr0_regnum,
						8 /* Raw offset.  */,
						bt->builtin_uint64});
	  break;

	default:
	  error (_("Unexpected device id 0x%" PRIx32), device_id);
	}

      set_gdbarch_num_pseudo_regs (gdbarch, data->enabled_pseudo_regs.size ());
      set_gdbarch_pseudo_register_read_value (
	  gdbarch, intelgt_pseudo_register_read_value);
      set_gdbarch_pseudo_register_write (gdbarch,
					 intelgt_pseudo_register_write);
      set_tdesc_pseudo_register_type (gdbarch, intelgt_pseudo_register_type);
      set_tdesc_pseudo_register_name (gdbarch, intelgt_pseudo_register_name);
      set_gdbarch_read_pc (gdbarch, intelgt_read_pc);
      set_gdbarch_write_pc (gdbarch, intelgt_write_pc);
      set_gdbarch_register_reggroup_p (gdbarch, intelgt_register_reggroup_p);
    }

  set_gdbarch_register_type (gdbarch, intelgt_register_type);
  set_gdbarch_dwarf2_reg_to_regnum (gdbarch, intelgt_dwarf_reg_to_regnum);

  set_gdbarch_skip_prologue (gdbarch, intelgt_skip_prologue);
  set_gdbarch_inner_than (gdbarch, core_addr_greaterthan);
  set_gdbarch_unwind_pc (gdbarch, intelgt_unwind_pc);
  dwarf2_append_unwinders (gdbarch);
  frame_unwind_append_unwinder (gdbarch, &intelgt_unwinder);

  /* Normalize Intelgt GPU addresses to canonical form.  This hook is
     essential for core file reads to work with addresses in non-canonical
     forms.  */
  set_gdbarch_remove_non_address_bits_memory
    (gdbarch, intelgt_remove_non_address_bits_memory);

  set_gdbarch_return_value_as_value (gdbarch, intelgt_return_value_as_value);
  set_gdbarch_supports_return_cmd (gdbarch, false);

  set_gdbarch_memory_insert_breakpoint (gdbarch,
					intelgt_memory_insert_breakpoint);
  set_gdbarch_memory_remove_breakpoint (gdbarch,
					intelgt_memory_remove_breakpoint);
  set_gdbarch_program_breakpoint_here_p (gdbarch,
					 intelgt_program_breakpoint_here_p);
  set_gdbarch_breakpoint_kind_from_pc (gdbarch,
				       intelgt_breakpoint_kind_from_pc);
  set_gdbarch_sw_breakpoint_from_kind (gdbarch,
				       intelgt_sw_breakpoint_from_kind);
  set_gdbarch_can_leave_breakpoints (gdbarch, true);
  set_gdbarch_have_continuable_breakpoint (gdbarch, true);
  dwarf2_frame_set_init_reg (gdbarch, intelgt_init_reg);

  /* Disassembly.  */
  set_gdbarch_print_insn (gdbarch, intelgt_print_insn);

  set_gdbarch_active_lanes_mask (gdbarch, intelgt_active_lanes_mask);

  /* Core file support.  */
  set_gdbarch_gcore_bfd_target (gdbarch, "elf64-intelgt");
  set_gdbarch_find_memory_regions (gdbarch, intelgt_find_memory_regions);
  // FIXME: Uncomment the following line to allow core file generation
  // on intelgt targets via `gcore` command.
  // set_gdbarch_make_corefile_notes (gdbarch, intelgt_make_corefile_notes);
  set_gdbarch_core_load_hook (gdbarch, intelgt_core_load_hook);
  set_gdbarch_iterate_over_regset_sections
    (gdbarch, intelgt_iterate_over_regset_sections);
  set_gdbarch_core_pid_to_str (gdbarch, intelgt_core_pid_to_str);
  set_gdbarch_core_read_description
    (gdbarch, intelgt_core_read_description);
  set_gdbarch_entry_point (gdbarch, intelgt_entry_point);
  set_gdbarch_get_siginfo_type (gdbarch, intelgt_get_siginfo_type);
  set_gdbarch_core_xfer_siginfo (gdbarch, intelgt_core_xfer_siginfo);

#if defined (USE_WIN32API)
  set_gdbarch_has_dos_based_file_system (gdbarch, 1);
#endif

  set_gdbarch_address_class_name_to_type_flags
    (gdbarch, intelgt_address_class_name_to_type_flags);
  set_gdbarch_address_class_type_flags_to_name
    (gdbarch, intelgt_address_class_type_flags_to_name);
  set_gdbarch_translate_address (gdbarch, intelgt_translate_address);
  set_gdbarch_cast_address_class_pointer (gdbarch,
					  intelgt_cast_address_class_pointer);
  set_gdbarch_address_class_type_flags
    (gdbarch, intelgt_address_class_type_flags);

  set_gdbarch_is_inferior_device (gdbarch, true);
  set_gdbarch_thread_workgroup (gdbarch, intelgt_thread_workgroup);
  set_gdbarch_current_workitem_local_id (gdbarch,
					 intelgt_current_workitem_local_id);
  set_gdbarch_current_workitem_global_id (gdbarch,
					  intelgt_current_workitem_global_id);
  set_gdbarch_all_workitem_local_ids (gdbarch, intelgt_all_workitem_local_ids);
  set_gdbarch_workitem_local_size (gdbarch, intelgt_workitem_local_size);
  set_gdbarch_workitem_global_size (gdbarch, intelgt_workitem_global_size);
  set_gdbarch_kernel_instance_id (gdbarch, intelgt_kernel_instance_id);
  set_gdbarch_update_architecture (gdbarch, intelgt_update_architecture);

  /* Enable inferior call support.  */
  set_gdbarch_push_dummy_call (gdbarch, intelgt_push_dummy_call);
  set_gdbarch_unwind_sp (gdbarch, intelgt_unwind_sp);
  set_gdbarch_frame_align (gdbarch, intelgt_frame_align);
  set_gdbarch_return_in_first_hidden_param_p (
    gdbarch, intelgt_return_in_first_hidden_param_p);
  set_gdbarch_value_arg_coerce (gdbarch, intelgt_value_arg_coerce);
  set_gdbarch_dummy_id (gdbarch, intelgt_dummy_id);
  set_gdbarch_call_dummy_location (gdbarch, AT_CUSTOM_POINT);
  set_gdbarch_reserve_stack_space (gdbarch, intelgt_reserve_stack_space);
  set_gdbarch_push_dummy_code (gdbarch, intelgt_push_dummy_code);
  set_gdbarch_get_inferior_call_return_value (
    gdbarch, intelgt_get_inferior_call_return_value);

  set_gdbarch_adjust_breakpoint_address (gdbarch,
					 intelgt_adjust_breakpoint_address);
  set_gdbarch_lane_re_enable_pc (gdbarch, intelgt_lane_re_enable_pc);

  /* Atomic sequence stepping.  */
  set_gdbarch_needs_displaced_step (gdbarch, intelgt_needs_displaced_step);
  set_gdbarch_max_insn_length (gdbarch, intelgt::MAX_INST_LENGTH);
  set_gdbarch_displaced_step_prepare (gdbarch, intelgt_displaced_step_prepare);
  set_gdbarch_displaced_step_copy_insn (gdbarch,
					intelgt_displaced_step_copy_insn);
  set_gdbarch_displaced_step_finish (gdbarch, intelgt_displaced_step_finish);
  set_gdbarch_displaced_step_fixup (gdbarch, intelgt_displaced_step_fixup);
  set_gdbarch_get_next_pcs (gdbarch, intelgt_get_next_pcs);
  set_gdbarch_displaced_step_hw_singlestep
    (gdbarch, intelgt_displaced_step_hw_singlestep);
  set_gdbarch_report_signal_info (gdbarch, intelgt_report_signal_info);

  set_gdbarch_imprecise_pagefault_reporting
    (gdbarch, intelgt_imprecise_pagefault_reporting);

  return gdbarch;
}

/* Dump the target specific data for this architecture.  */

static void
intelgt_dump_tdep (gdbarch *gdbarch, ui_file *file)
{
  /* Implement target-specific print output if and
     when gdbarch_tdep is defined for this architecture.  */
}

static void
show_intelgt_debug (ui_file *file, int from_tty,
		    cmd_list_element *c, const char *value)
{
  gdb_printf (file, _("Intel(R) Graphics Technology debugging is "
		      "%s.\n"), value);
}

INIT_GDB_FILE (intelgt_tdep)
{
  gdbarch_register (bfd_arch_intelgt, intelgt_gdbarch_init,
		    intelgt_dump_tdep);

  /* Debugging flag.  */
  add_setshow_boolean_cmd ("intelgt", class_maintenance, &intelgt_debug,
			   _("Set Intel(R) Graphics Technology debugging."),
			   _("Show Intel(R) Graphics Technology debugging."),
			   _("When on, Intel(R) Graphics Technology debugging"
			     "is enabled."),
			   nullptr,
			   show_intelgt_debug,
			   &setdebuglist, &showdebuglist);

  /* We need to invalidate the cache at every target resume, as we do not know,
     whether the cached implicit arguments are valid at the next stop.
     We need to do that even when the stop was not shown to the user,
     e.g., after a breakpoint condition was evaluated to false and the stop
     did not occur.  */
  gdb::observers::target_resumed_internal.attach
    (intelgt_on_target_resumed_internal, "intelgt");
#if defined (HAVE_LIBYAML_CPP)
  gdb::observers::solib_loaded.attach (intelgt_on_solib_loaded, "intelgt");
  gdb::observers::solib_unloaded.attach (intelgt_on_solib_unloaded, "intelgt");
#endif /* defined (HAVE_LIBYAML_CPP) */
#if GDB_SELF_TEST
  selftests::register_test
    ("intelgt::read_field_basic",
     intelgt_implicit_args::selftests::test_read_field_basic);
  selftests::register_test
    ("intelgt::read_field_endian",
     intelgt_implicit_args::selftests::test_read_field_endian);
  selftests::register_test
    ("intelgt::read_field_bounds",
     intelgt_implicit_args::selftests::test_read_field_bounds);
  selftests::register_test
    ("intelgt::get_simd_width_v0",
     intelgt_implicit_args::selftests::test_get_simd_width_v0);
  selftests::register_test
    ("intelgt::get_simd_width_unknown_version",
     intelgt_implicit_args::selftests::test_get_simd_width_unknown_version);
  selftests::register_test
    ("intelgt::get_local_size_v0",
     intelgt_implicit_args::selftests::test_get_local_size_v0);
  selftests::register_test
    ("intelgt::get_global_size_v0",
     intelgt_implicit_args::selftests::test_get_global_size_v0);
  selftests::register_test
    ("intelgt::get_local_size_truncated",
     intelgt_implicit_args::selftests::test_get_local_size_truncated);
  selftests::register_test
    ("intelgt::get_local_size_v1",
     intelgt_implicit_args::selftests::test_get_local_size_v1);
  selftests::register_test
    ("intelgt::get_global_size_v1",
     intelgt_implicit_args::selftests::test_get_global_size_v1);
#endif /* GDB_SELF_TEST.  */
}
