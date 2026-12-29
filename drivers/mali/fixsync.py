#!/usr/bin/env python3
# After the kbase patches are applied to Mesa (drivers/mali/mali.sh): in
# kbase_kmod_jm_clean_imports(), also ask kbase itself (KBASE_IOCTL_MEM_SYNC,
# clean then invalidate) to sync each non-coherent dma-buf import. The
# DMA_BUF_IOCTL_SYNC alone does not reach the Mali device on MT6833
# (kbase r38p1 + dma-heap): CPU-written textures stay in the CPU cache and
# the GPU reads stale lines (black icons, speckled textures on screen).
import sys

BLOCK = """      /* msh: MT6833 r38 dma-heap sync does not reach the Mali device; ask
       * kbase itself to clean and invalidate (drivers/mali/fixsync.py). */
      {
         struct kbase_ioctl_mem_sync ms = {
            .handle = bo->gpu_va,
            .user_addr = (uintptr_t)bo->cpu_ptr,
            .size = bo->base.size,
            .type = BASE_SYNCSET_OP_MSYNC,
         };
         if (ioctl(kd->base.fd, KBASE_IOCTL_MEM_SYNC, &ms))
            mesa_logw_once("kbase: MEM_SYNC clean failed: %s",
                           strerror(errno));
         ms.type = BASE_SYNCSET_OP_CSYNC;
         if (ioctl(kd->base.fd, KBASE_IOCTL_MEM_SYNC, &ms))
            mesa_logw_once("kbase: MEM_SYNC invalidate failed: %s",
                           strerror(errno));
      }
"""

path = sys.argv[1]
src = open(path).read()
fn = src.find("kbase_kmod_jm_clean_imports(struct pan_kmod_dev *dev)")
if fn < 0:
   sys.exit("fixsync: clean_imports not found in " + path)
anchor = "DMA_BUF_IOCTL_SYNC failed"
at = src.find(anchor, fn)
if at < 0:
   sys.exit("fixsync: DMA_BUF_IOCTL_SYNC failure log not found in " + path)
unlock = src.find("simple_mtx_unlock(&kd->nc_lock);", at)
if unlock < 0:
   sys.exit("fixsync: nc_lock unlock not found in " + path)
# Insert before the list_for_each_entry loop's closing brace, which is the
# line just above the unlock.
line_start = src.rfind("\n", 0, unlock) + 1
prev_start = src.rfind("\n", 0, line_start - 1) + 1
if src[prev_start:line_start].strip() != "}":
   sys.exit("fixsync: unexpected loop end line: " + src[prev_start:line_start])
open(path, "w").write(src[:prev_start] + BLOCK + src[prev_start:])
print("fixsync: MEM_SYNC installed in", path)
