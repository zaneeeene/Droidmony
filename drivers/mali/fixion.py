#!/usr/bin/env python3
# After the kbase patches are applied to Mesa (drivers/mali/mali.sh): make
# the ION fallback usable on MT6833/FrostKernel, whose ion driver
#  - returns EINVAL from ION_IOC_HEAP_QUERY after filling the heap list, and
#  - uses the old MTK alloc ABI (32-byte struct, handle out at offset 24,
#    then ION_IOC_SHARE nr 4 with an 8-byte {handle, fd} struct) instead of
#    the new-ABI alloc that returns an fd directly.
# With /dev/ion reachable in the guest (runtime/sys.cc), PanVK then
# allocates host-visible BOs as dma-buf imports, which this kernel maps
# correctly for the GPU (unlike its broken SAME_VA MEM_ALLOC mappings).
import sys

path = sys.argv[1]
src = open(path).read()

old_q = "         if (!ioctl(ion, KBASE_ION_IOC_HEAP_QUERY, &q)) {\n"
if src.count(old_q) != 1:
   sys.exit("fixion: heap query gate not found in " + path)
src = src.replace(old_q, "         ioctl(ion, KBASE_ION_IOC_HEAP_QUERY, &q); /* msh: EINVAL after filling on FrostKernel */\n         {\n")

old_a = """   if (kbase_dev->heap_is_ion) {
      struct kbase_ion_alloc ia = {
         .len = alloc.len,
         .heap_id_mask = kbase_dev->ion_heap_mask,
         .flags = 1, /* ION_FLAG_CACHED */
      };
      if (ioctl(kbase_dev->dma_heap_fd, KBASE_ION_IOC_ALLOC, &ia)) {
         mesa_loge("kbase: ION_IOC_ALLOC failed: %s", strerror(errno));
         return NULL;
      }
      alloc.fd = ia.fd;
   } else if"""
new_a = """   if (kbase_dev->heap_is_ion) {
      /* msh: MTK old-ABI ion first (drivers/mali/fixion.py), then new ABI. */
      struct { uint64_t len; uint64_t a; uint32_t mask; uint32_t b; uint32_t handle; uint32_t c; } mia = {
         .len = alloc.len, .mask = kbase_dev->ion_heap_mask,
      };
      struct { uint32_t handle; int fd; } ms = { 0, -1 };
      if (!ioctl(kbase_dev->dma_heap_fd, _IOC(3, 'I', 0, 32), &mia)) {
         ms.handle = mia.handle;
         if (ioctl(kbase_dev->dma_heap_fd, _IOC(3, 'I', 4, 8), &ms) == 0 && ms.fd >= 0) {
            alloc.fd = ms.fd;
         } else {
            mesa_loge("kbase: MTK ION share failed: %s", strerror(errno));
            return NULL;
         }
      } else {
         struct kbase_ion_alloc ia = {
            .len = alloc.len,
            .heap_id_mask = kbase_dev->ion_heap_mask,
            .flags = 1, /* ION_FLAG_CACHED */
         };
         if (ioctl(kbase_dev->dma_heap_fd, KBASE_ION_IOC_ALLOC, &ia)) {
            mesa_loge("kbase: ION_IOC_ALLOC failed: %s", strerror(errno));
            return NULL;
         }
         alloc.fd = ia.fd;
      }
   } else if"""
if src.count(old_a) != 1:
   sys.exit("fixion: ion alloc branch not found in " + path)
src = src.replace(old_a, new_a)

old_b = """   if (!exclusive_vm &&
       !(kmod_flags & (PAN_KMOD_BO_FLAG_EXECUTABLE |
                       PAN_KMOD_BO_FLAG_ALLOC_ON_FAULT |
                       PAN_KMOD_BO_FLAG_CSF_EVENT))) {"""
new_b = """   if ((kbase_dev->heap_is_ion &&
        !(kmod_flags & (PAN_KMOD_BO_FLAG_EXECUTABLE | PAN_KMOD_BO_FLAG_CSF_EVENT |
                        PAN_KMOD_BO_FLAG_ALLOC_ON_FAULT))) ||
       (!exclusive_vm &&
        !(kmod_flags & (PAN_KMOD_BO_FLAG_EXECUTABLE |
                        PAN_KMOD_BO_FLAG_ALLOC_ON_FAULT |
                        PAN_KMOD_BO_FLAG_CSF_EVENT)))) { /* msh: ion path even with a VM (fixion.py) */"""
if src.count(old_b) != 1:
   sys.exit("fixion: bo_alloc condition not found in " + path)
src = src.replace(old_b, new_b)
open(path, "w").write(src)
print("fixion: MTK ION path installed in", path)
