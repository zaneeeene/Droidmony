#!/usr/bin/env python3
# After the kbase patches are applied to Mesa (drivers/mali/mali.sh): in
# kbase_kmod_flush_bo_map_syncs(), do not skip MEM_SYNC for BOs the kernel
# marked CPU-coherent. On MT6833 (kbase r38p1) that marking is wrong in
# practice: CPU writes through cached mappings stay invisible to the GPU
# (black icons, speckled textures), so flush every mapped range for real.
import sys

path = sys.argv[1]
src = open(path).read()
fn = src.find("kbase_kmod_flush_bo_map_syncs(struct pan_kmod_dev *dev)")
if fn < 0:
   sys.exit("fixflush: flush_bo_map_syncs not found in " + path)
old = """      /* System-coherent regions (dma-heap imports on DDKs that report
       * BASE_MEM_COHERENT_SYSTEM) need no MEM_SYNC; the ioctl rejects
       * them with EINVAL. */
      if (kbase_bo->cpu_gpu_coherent)
         continue;
"""
# The comment above the check may differ; fall back to just the check lines.
if old in src[fn:]:
   src = src[:fn] + src[fn:].replace(old, "      /* msh: coherency marking is not trusted on MT6833 (fixflush.py). */\n", 1)
else:
   check = "      if (kbase_bo->cpu_gpu_coherent)\n         continue;\n"
   at = src.find(check, fn)
   if at < 0:
      sys.exit("fixflush: coherent skip not found in " + path)
   src = src[:at] + "      /* msh: coherency marking is not trusted on MT6833 (fixflush.py). */\n" + src[at + len(check):]
open(path, "w").write(src)
print("fixflush: mapped-range MEM_SYNC forced in", path)
