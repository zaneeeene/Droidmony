#!/usr/bin/env python3
# After the kbase patches are applied to Mesa (drivers/mali/mali.sh): in the
# native allocation path, always use the kernel's alloc_gpu_va as the device
# address. MT6833 kbase r38 returns BASE_MEM_SAME_VA yet mmap() gives a CPU
# VA unrelated to gpu_va (0x41000 vs 0x6fde...), so jobs embedded the CPU VA
# and the GPU read/wrote the wrong pages (all-zero copies and textures).
import sys

path = sys.argv[1]
src = open(path).read()
old = "   kbase_bo->gpu_va = kbase_bo->same_va ? (uintptr_t)cpu_ptr : alloc_gpu_va;\n"
if src.count(old) != 1:
   sys.exit("fixalloc: expected exactly one alloc gpu_va assignment in " + path)
new = """   /* msh: kernel VA, not the mmap result (drivers/mali/fixalloc.py). */
   kbase_bo->gpu_va = alloc_gpu_va;
   mesa_logi("kbase: msh alloc gpu_va=0x%llx cpu=%p same_va=%d",
             (unsigned long long)alloc_gpu_va, cpu_ptr, kbase_bo->same_va);
"""
open(path, "w").write(src.replace(old, new))
print("fixalloc: kernel GPU VA forced in", path)
