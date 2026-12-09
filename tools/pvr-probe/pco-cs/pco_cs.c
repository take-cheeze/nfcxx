/*
 * SPDX-License-Identifier: MIT
 * SPDX-FileCopyrightText: 2022-2025 Imagination Technologies Ltd.
 * SPDX-FileCopyrightText: 2015 Intel Corporation (vk_spirv_to_nir)
 *
 * pco_cs.c -- compile a SPIR-V compute shader with Mesa's PowerVR compiler (pco), the way Mesa's
 * Vulkan driver does, and print the USC code with the registers it expects its inputs in.
 *
 * Built inside a Mesa 26.2 tree (tools/pvr-probe/pco-cs/build.sh). It follows
 * pvr_compute_pipeline_compile() in src/imagination/vulkan/pvr_arch_pipeline.c step for step, with the
 * Vulkan objects that function reads replaced by what the shader itself declares:
 *
 *   - the pipeline layout: one descriptor set layout per set the shader names, its bindings in
 *     binding order with the driver's descriptor sizes (pvr_descriptor_size(): 4 dwords for a
 *     uniform or storage buffer); dynamic buffers are not supported;
 *   - the push-constant range: the block the shader declares;
 *   - the device's features: none of the optional ones (robustBufferAccess, nullDescriptor);
 *   - the device's runtime info: computed from the device info as drm-shim's pvr_noop.c does.
 *
 * The functions marked "from pvr_arch_pipeline.c" or "from pvr_noop.c" are copies (MIT, Imagination
 * Technologies), cut down to the compute stage. Everything else is this file's.
 *
 * Usage: pco_cs [-d bxm|bxs] [-o OUT.bin] [-p] IN.spv
 *   -d   the core: bxm = BXM-4-64, BVNC 36.56.104.183 (Allwinner A733, the default);
 *        bxs = BXS-4-64, BVNC 36.53.104.796 (TI AM62P)
 *   -o   write the USC code there
 *   -p   print pco's IR after compiling (PCO_DEBUG_PRINT=cs,verbose prints every pass)
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "compiler/nir/nir.h"
#include "compiler/spirv/nir_spirv.h"
#include "compiler/glsl_types.h"
#include "util/ralloc.h"
#include "util/u_math.h"
#include "util/bitset.h"
#include "util/macros.h"

#include "hwdef/rogue_hw_utils.h"
#include "hwdef/rogue_hw_defs.h"
#include "pco/pco.h"
#include "pco/pco_data.h"
#include "pco_uscgen_programs.h" /* pco_usclib_0_nir, the USC library as NIR */
#include "pvr_device_info.h"
#include "device_info/bxm-4-64.h"
#include "device_info/bxs-4-64.h"

/* Max descriptor sets the harness lays out (PVR_MAX_DESCRIPTOR_SETS in the driver). */
#define MAX_SETS 4
#define MAX_BINDINGS 32
#define BUFFER_DESC_DWORDS 4 /* sizeof(struct pvr_buffer_descriptor) / 4: addr lo, addr hi, size, offset */

/* ---- from pvr_noop.c: the runtime info the kernel driver would report ---- */

static inline uint32_t rogue_num_phantoms(const struct pvr_device_info *dev_info)
{
   return DIV_ROUND_UP(PVR_GET_FEATURE_VALUE(dev_info, num_clusters, 1U), 4U);
}

static inline uint32_t rogue_common_store_partition_space_size(const struct pvr_device_info *dev_info)
{
   const uint32_t max_partitions = PVR_GET_FEATURE_VALUE(dev_info, max_partitions, 0U);
   const uint32_t tile_size_x = PVR_GET_FEATURE_VALUE(dev_info, tile_size_x, 0U);
   const uint32_t tile_size_y = PVR_GET_FEATURE_VALUE(dev_info, tile_size_y, 0U);

   if (tile_size_x == 16U && tile_size_y == 16U) {
      uint32_t usc_min_output_registers_per_pix =
         PVR_GET_FEATURE_VALUE(dev_info, usc_min_output_registers_per_pix, 0U);

      return tile_size_x * tile_size_y * max_partitions * usc_min_output_registers_per_pix;
   }

   return max_partitions * 1024U;
}

static inline uint32_t rogue_common_store_alloc_region_size(const struct pvr_device_info *dev_info)
{
   uint32_t alloc_region_size;
   const uint32_t common_store_size_in_dwords =
      PVR_GET_FEATURE_VALUE(dev_info, common_store_size_in_dwords, 512U * 4U * 4U);

   alloc_region_size = common_store_size_in_dwords - (256U * 4U) -
                       rogue_common_store_partition_space_size(dev_info);

   if (PVR_HAS_QUIRK(dev_info, 44079)) {
      uint32_t common_store_split_point = (768U * 4U * 4U);

      return MIN2(common_store_split_point - (256U * 4U), alloc_region_size);
   }

   return alloc_region_size;
}

static inline uint32_t rogue_max_coeffs(const struct pvr_device_info *dev_info)
{
   uint32_t max_coeff_additional_portion = ROGUE_MAX_VERTEX_SHARED_REGISTERS;
   uint32_t pending_allocation_shared_regs = 2U * 1024U;
   uint32_t pending_allocation_coeff_regs = 0U;
   uint32_t num_phantoms = rogue_num_phantoms(dev_info);
   uint32_t tiles_in_flight = PVR_GET_FEATURE_VALUE(dev_info, isp_max_tiles_in_flight, 0U);
   uint32_t max_coeff_pixel_portion = DIV_ROUND_UP(tiles_in_flight, num_phantoms);
   max_coeff_pixel_portion *= ROGUE_MAX_PIXEL_SHARED_REGISTERS;

   if (PVR_HAS_QUIRK(dev_info, 48492) && !PVR_HAS_FEATURE(dev_info, compute_overlap))
      pending_allocation_coeff_regs = 2U * 1024U;

   if (PVR_HAS_ENHANCEMENT(dev_info, 38748))
      pending_allocation_shared_regs = 0;

   if (PVR_HAS_ENHANCEMENT(dev_info, 38020))
      max_coeff_additional_portion += ROGUE_MAX_COMPUTE_SHARED_REGISTERS;

   return rogue_common_store_alloc_region_size(dev_info) + pending_allocation_coeff_regs -
          (max_coeff_pixel_portion + max_coeff_additional_portion + pending_allocation_shared_regs);
}

static inline uint32_t rogue_cdm_max_local_mem_size_regs(const struct pvr_device_info *dev_info)
{
   uint32_t available_coeffs_in_dwords = rogue_max_coeffs(dev_info);

   if (PVR_HAS_QUIRK(dev_info, 48492) && PVR_HAS_FEATURE(dev_info, roguexe) &&
       !PVR_HAS_FEATURE(dev_info, compute_overlap)) {
      available_coeffs_in_dwords -= ROGUE_CSRM_LINE_SIZE_IN_DWORDS * 2U;
   }

   return MIN2(available_coeffs_in_dwords, ROGUE_MAX_PER_KERNEL_LOCAL_MEM_SIZE_REGS);
}

/* ---- from vk_nir.c (src/vulkan/runtime): what vk_spirv_to_nir() runs after spirv_to_nir ---- */

static void vk_lowering(nir_shader *nir)
{
   NIR_PASS(_, nir, nir_lower_variable_initializers, nir_var_function_temp);
   NIR_PASS(_, nir, nir_lower_returns);
   NIR_PASS(_, nir, nir_inline_functions);
   NIR_PASS(_, nir, nir_opt_copy_prop);
   NIR_PASS(_, nir, nir_opt_constant_folding);
   NIR_PASS(_, nir, nir_opt_deref);
   nir_remove_non_cmat_call_entrypoints(nir);
   NIR_PASS(_, nir, nir_lower_variable_initializers, ~0);
   NIR_PASS(_, nir, nir_split_var_copies);
   NIR_PASS(_, nir, nir_split_per_member_structs);
   NIR_PASS(_, nir, nir_remove_dead_variables,
            nir_var_shader_in | nir_var_shader_out | nir_var_system_value, NULL);
   NIR_PASS(_, nir, nir_propagate_invariant, false);
}

/* ---- the pipeline layout the shader implies ---- */

enum binding_kind { B_NONE, B_BUFFER, B_OTHER };

struct layout {
   unsigned set_count;
   unsigned binding_count[MAX_SETS];
   enum binding_kind kind[MAX_SETS][MAX_BINDINGS];
   unsigned count[MAX_SETS][MAX_BINDINGS];   /* descriptorCount */
   unsigned offset[MAX_SETS][MAX_BINDINGS];  /* in bytes, as pvr_descriptor_set_layout_binding.offset */
   unsigned size[MAX_SETS];                  /* bytes */
   unsigned push_dwords;
};

static void die(const char *msg)
{
   fprintf(stderr, "pco_cs: %s\n", msg);
   exit(1);
}

static struct layout layout_from_shader(nir_shader *nir)
{
   struct layout l = { 0 };

   nir_foreach_variable_with_modes (var, nir, nir_var_mem_ubo | nir_var_mem_ssbo | nir_var_uniform | nir_var_image) {
      unsigned set = var->data.descriptor_set, b = var->data.binding;
      if (set >= MAX_SETS || b >= MAX_BINDINGS)
         die("descriptor set or binding out of the harness's range");
      bool buffer = var->data.mode & (nir_var_mem_ubo | nir_var_mem_ssbo);
      l.kind[set][b] = buffer ? B_BUFFER : B_OTHER;
      l.count[set][b] = glsl_type_is_array(var->type) ? glsl_get_aoa_size(var->type) : 1;
      l.binding_count[set] = MAX2(l.binding_count[set], b + 1);
      l.set_count = MAX2(l.set_count, set + 1);
   }
   for (unsigned s = 0; s < l.set_count; ++s) {
      for (unsigned b = 0; b < l.binding_count[s]; ++b) {
         if (l.kind[s][b] == B_OTHER)
            die("only uniform and storage buffers are laid out (no images or samplers yet)");
         l.offset[s][b] = l.size[s];
         if (l.kind[s][b] == B_BUFFER)
            l.size[s] += l.count[s][b] * BUFFER_DESC_DWORDS * 4;
      }
   }
   nir_foreach_variable_with_modes (var, nir, nir_var_mem_push_const) {
      unsigned sz = glsl_get_explicit_size(var->type, false);
      l.push_dwords = MAX2(l.push_dwords, DIV_ROUND_UP(sz, 4));
   }
   return l;
}

/* ---- from pvr_arch_pipeline.c, for the compute stage ---- */

static void allocate_val(pco_range *allocation_list, unsigned *counter, unsigned location,
                         unsigned dwords_each)
{
   allocation_list[location] = (pco_range){ .start = *counter, .count = dwords_each };
   *counter += dwords_each;
}

/* pvr_init_descriptors */
static void init_descriptors(pco_data *data, const struct layout *l)
{
   data->common.robust_buffer_access = false;
   data->common.null_descriptor = false;
   data->common.image_2d_view_of_3d = false;

   for (unsigned s = 0; s < l->set_count; ++s) {
      pco_descriptor_set_data *dsd = &data->common.desc_sets[s];
      if (!l->binding_count[s])
         continue;
      dsd->binding_count = l->binding_count[s];
      dsd->bindings = rzalloc_array_size(NULL, sizeof(*dsd->bindings), dsd->binding_count);
   }
}

/* pvr_alloc_cs_sysvals */
static void alloc_cs_sysvals(pco_data *data, nir_shader *nir)
{
   BITSET_DECLARE(system_values_read, SYSTEM_VALUE_MAX);
   BITSET_COPY(system_values_read, nir->info.system_values_read);

   gl_system_value vtxin_sys_vals[] = { SYSTEM_VALUE_LOCAL_INVOCATION_INDEX };
   gl_system_value coeff_sys_vals[] = { SYSTEM_VALUE_WORKGROUP_ID, SYSTEM_VALUE_NUM_WORKGROUPS };

   for (unsigned u = 0; u < ARRAY_SIZE(vtxin_sys_vals); ++u) {
      if (BITSET_TEST(system_values_read, vtxin_sys_vals[u])) {
         nir_intrinsic_op op = nir_intrinsic_from_system_value(vtxin_sys_vals[u]);
         unsigned dwords = nir_intrinsic_infos[op].dest_components;
         allocate_val(data->common.sys_vals, &data->common.vtxins, vtxin_sys_vals[u], dwords);
         BITSET_CLEAR(system_values_read, vtxin_sys_vals[u]);
      }
   }

   for (unsigned u = 0; u < ARRAY_SIZE(coeff_sys_vals); ++u) {
      if (BITSET_TEST(system_values_read, coeff_sys_vals[u])) {
         nir_intrinsic_op op = nir_intrinsic_from_system_value(coeff_sys_vals[u]);
         unsigned dwords = nir_intrinsic_infos[op].dest_components;
         if (dwords > 1 && data->common.coeffs & 1)
            ++data->common.coeffs;
         allocate_val(data->common.sys_vals, &data->common.coeffs, coeff_sys_vals[u], dwords);
         BITSET_CLEAR(system_values_read, coeff_sys_vals[u]);
      }
   }

   /* The driver asserts the rest were lowered away (check_unused_sysvals); say which were not. */
   unsigned i;
   BITSET_FOREACH_SET (i, system_values_read, SYSTEM_VALUE_MAX)
      fprintf(stderr, "pco_cs: warning: system value %s left unallocated\n", gl_system_value_name(i));
}

/* pvr_alloc_cs_shmem */
static void alloc_cs_shmem(pco_data *data, nir_shader *nir)
{
   data->cs.zero_shmem = nir->info.zero_initialize_shared_memory;
   data->cs.shmem.count = nir->info.shared_size;

   if (data->cs.global_shmem) {
      data->cs.shmem.start = data->common.shareds;
      data->common.shareds += 2;
   } else {
      data->cs.shmem.start = data->common.coeffs;
      data->common.coeffs += data->cs.shmem.count;
      data->cs.shmem.count >>= 2;
   }
}

/* pvr_setup_descriptors, without dynamic buffers */
static void setup_descriptors(pco_data *data, const struct layout *l)
{
   data->common.shareds = ALIGN_POT(data->common.shareds, 4);

   for (unsigned s = 0; s < l->set_count; ++s) {
      pco_descriptor_set_data *dsd = &data->common.desc_sets[s];
      if (!l->binding_count[s] || !dsd->used)
         continue;
      dsd->range.start = data->common.shareds;
      dsd->range.count = l->size[s] / 4;
      data->common.shareds += l->size[s] / 4;
      for (unsigned b = 0; b < l->binding_count[s]; ++b) {
         if (l->kind[s][b] == B_NONE)
            continue;
         dsd->bindings[b].range = (pco_range){
            .start = dsd->range.start + l->offset[s][b] / 4,
            .count = BUFFER_DESC_DWORDS * l->count[s][b],
            .stride = BUFFER_DESC_DWORDS,
         };
      }
   }

   if (data->common.push_consts.used > 0) {
      unsigned count = data->common.push_consts.used;
      if (count == ~0U)
         count = l->push_dwords;
      data->common.push_consts.range = (pco_range){ .start = data->common.shareds, .count = count };
      data->common.shareds += count;
   }

   if (data->common.uses.point_sampler) {
      data->common.shareds = ALIGN_POT(data->common.shareds, 4);
      data->common.point_sampler = (pco_range){ .start = data->common.shareds,
                                                .count = ROGUE_NUM_TEXSTATE_DWORDS };
      data->common.shareds += ROGUE_NUM_TEXSTATE_DWORDS;
   }

   /* The driver reserves these whether or not the shader spills ("if (true || ...)"). */
   data->common.spill_info = (pco_range){ .start = data->common.shareds, .count = 3 };
   data->common.shareds += 3;

   if (data->common.scratch) {
      data->common.scratch_info = (pco_range){ .start = data->common.shareds, .count = 3 };
      data->common.shareds += 3;
   }
}

/* ---- the program ---- */

static uint32_t *read_file(const char *path, size_t *len)
{
   FILE *f = fopen(path, "rb");
   if (!f)
      die("cannot open the input");
   fseek(f, 0, SEEK_END);
   long n = ftell(f);
   fseek(f, 0, SEEK_SET);
   uint32_t *buf = malloc(n);
   if (fread(buf, 1, n, f) != (size_t)n)
      die("cannot read the input");
   fclose(f);
   *len = n;
   return buf;
}

static void range(const char *what, const char *file, pco_range r)
{
   if (r.count)
      printf("%-28s %s%u..%s%u (%u dwords)\n", what, file, r.start, file, r.start + r.count - 1, r.count);
}

int main(int argc, char **argv)
{
   const char *core = "bxm", *out = NULL, *in = NULL;
   bool print_ir = false;

   for (int i = 1; i < argc; ++i) {
      if (!strcmp(argv[i], "-d") && i + 1 < argc)
         core = argv[++i];
      else if (!strcmp(argv[i], "-o") && i + 1 < argc)
         out = argv[++i];
      else if (!strcmp(argv[i], "-p"))
         print_ir = true;
      else if (argv[i][0] != '-' && !in)
         in = argv[i];
      else {
         fprintf(stderr, "usage: pco_cs [-d bxm|bxs] [-o OUT.bin] [-p] IN.spv\n");
         return 2;
      }
   }
   if (!in) {
      fprintf(stderr, "usage: pco_cs [-d bxm|bxs] [-o OUT.bin] [-p] IN.spv\n");
      return 2;
   }

   const struct pvr_device_info *dev_info;
   if (!strcmp(core, "bxm"))
      dev_info = &pvr_device_info_36_56_104_183;
   else if (!strcmp(core, "bxs"))
      dev_info = &pvr_device_info_36_53_104_796;
   else
      die("-d takes bxm or bxs");
   if (!PVR_HAS_FEATURE(dev_info, compute))
      die("the device info says this core has no compute");

   struct pvr_device_runtime_info rt = {
      .max_coeffs = rogue_max_coeffs(dev_info),
      .cdm_max_local_mem_size_regs = rogue_cdm_max_local_mem_size_regs(dev_info),
      .reserved_shared_size = rogue_common_store_alloc_region_size(dev_info),
      .total_reserved_partition_size = rogue_common_store_partition_space_size(dev_info),
      .num_phantoms = rogue_num_phantoms(dev_info),
      .core_count = 1,
   };

   void *mem_ctx = ralloc_context(NULL);
   pco_ctx *ctx = pco_ctx_create(dev_info, &rt, mem_ctx);
   pco_ctx_setup_usclib(ctx, pco_usclib_0_nir, sizeof(pco_usclib_0_nir));
   glsl_type_singleton_init_or_ref();

   size_t spv_len;
   uint32_t *spv = read_file(in, &spv_len);
   nir_shader *nir = spirv_to_nir(spv, spv_len / 4, NULL, MESA_SHADER_COMPUTE, "main",
                                  pco_spirv_options(), pco_nir_options());
   if (!nir)
      die("spirv_to_nir failed");
   ralloc_steal(mem_ctx, nir);
   nir_validate_shader(nir, "after spirv_to_nir");
   vk_lowering(nir);

   struct layout l = layout_from_shader(nir);

   /* pvr_compute_pipeline_compile */
   pco_data data = { 0 };
   pco_preprocess_nir(ctx, nir, &data);
   init_descriptors(&data, &l);
   pco_lower_nir(ctx, nir, &data);
   pco_postprocess_nir(ctx, nir, &data);
   alloc_cs_sysvals(&data, nir);
   alloc_cs_shmem(&data, nir);
   setup_descriptors(&data, &l);

   pco_shader *cs = pco_trans_nir(ctx, nir, &data, mem_ctx);
   if (!cs)
      die("pco_trans_nir failed");
   pco_process_ir(ctx, cs);
   pco_encode_ir(ctx, cs);
   if (print_ir)
      pco_print_shader(cs, stdout, "after encoding");

   const uint8_t *bin = pco_shader_binary_data(cs);
   unsigned len = pco_shader_binary_size(cs);
   pco_data *d = pco_shader_data(cs);

   printf("# pco_cs: %s, BVNC %u.%u.%u.%u, Mesa pco\n", in, dev_info->ident.b, dev_info->ident.v,
          dev_info->ident.n, dev_info->ident.c);
   printf("usc_bytes                    %u\n", len);
   printf("workgroup_size               %u %u %u\n", d->cs.workgroup_size[0], d->cs.workgroup_size[1],
          d->cs.workgroup_size[2]);
   printf("temps                        %u\n", d->common.temps);
   printf("vtxins                       %u\n", d->common.vtxins);
   printf("coeffs                       %u\n", d->common.coeffs);
   printf("shareds                      %u\n", d->common.shareds);
   printf("entry_offset                 %u\n", d->common.entry_offset);
   range("local_invocation_index", "vi", d->common.sys_vals[SYSTEM_VALUE_LOCAL_INVOCATION_INDEX]);
   range("workgroup_id", "cf", d->common.sys_vals[SYSTEM_VALUE_WORKGROUP_ID]);
   range("num_workgroups", "cf", d->common.sys_vals[SYSTEM_VALUE_NUM_WORKGROUPS]);
   if (d->cs.shmem.count)
      printf("%-28s %s %u dwords at %s%u%s\n", "shared_memory", d->cs.global_shmem ? "global," : "coeffs,",
             d->cs.shmem.count, d->cs.global_shmem ? "sh" : "cf", d->cs.shmem.start,
             d->cs.zero_shmem ? ", zero-initialised" : "");
   for (unsigned s = 0; s < MAX_SETS; ++s) {
      const pco_descriptor_set_data *dsd = &d->common.desc_sets[s];
      if (!dsd->bindings || !dsd->used)
         continue;
      for (unsigned b = 0; b < dsd->binding_count; ++b) {
         if (!dsd->bindings[b].range.count)
            continue;
         char what[64];
         snprintf(what, sizeof(what), "set %u binding %u%s", s, b, dsd->bindings[b].used ? "" : " (unused)");
         range(what, "sh", dsd->bindings[b].range);
      }
   }
   range("push_constants", "sh", d->common.push_consts.range);
   range("spill_info", "sh", d->common.spill_info);
   range("scratch_info", "sh", d->common.scratch_info);

   printf("dwords");
   for (unsigned i = 0; i + 4 <= len; i += 4) {
      uint32_t dw;
      memcpy(&dw, bin + i, 4);
      printf(" %08x", dw);
   }
   printf("\n");

   if (out) {
      FILE *f = fopen(out, "wb");
      if (!f || fwrite(bin, 1, len, f) != len)
         die("cannot write the output");
      fclose(f);
   }

   ralloc_free(mem_ctx);
   return 0;
}
