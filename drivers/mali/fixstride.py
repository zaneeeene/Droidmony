#!/usr/bin/env python3
# After the kbase patches are applied to Mesa (drivers/mali/mali.sh): in
# kbase_probe_atom_stride(), keep stride 64 only when a v2 atom submitted at
# stride 64 echoes its atom_number and udata back. Some MediaTek kernels
# (MT6833, kbase r38p1) read stride 64 atoms with a leading seq_nr (the stock
# layout), so our atom_number is read at offset 48 and udata lands in the job
# chain slot: every real job then fails with BASE_JD_EVENT_JOB_CONFIG_FAULT
# reported on atom 0, and its submitter waits forever. Those kernels read
# stride 56 as v2 exactly as written (checked on device), so use 56 there.
import sys

BLOCK = """   /* msh: stride 64 kept only when a v2 atom at 64 echoes back (see
    * drivers/mali/fixstride.py). */
   {
      struct base_jd_atom probe64 = {
         .atom_number = 254,
         .udata = {{0x6d7368347670ull, 0x3234ull}},
      };
      struct kbase_ioctl_job_submit sub64 = {
         .addr = (uintptr_t)&probe64, .nr_atoms = 1, .stride = 64,
      };
      if (ioctl(fd, KBASE_IOCTL_JOB_SUBMIT, &sub64) == 0) {
         struct pollfd pfd2 = {.fd = fd, .events = POLLIN};
         if (poll(&pfd2, 1, 1000) > 0) {
            struct base_jd_event_v2 ev2 = {0};
            ssize_t n2 = read(fd, &ev2, sizeof(ev2));
            if (n2 == (ssize_t)sizeof(ev2) && ev2.atom_number == 254 &&
                ev2.udata.blob[0] == probe64.udata.blob[0])
               return 64;
         }
      }
      mesa_logi("kbase: JM stride 64 is not v2 on this kernel, stride 56");
      return 56;
   }
"""

path = sys.argv[1]
src = open(path).read()
marker = "unknown atom layout, stride 64"
at = src.find(marker)
if at < 0:
   sys.exit("fixstride: probe log line not found in " + path)
ret = src.find("return 64;", at)
if ret < 0:
   sys.exit("fixstride: return 64 after probe log not found in " + path)
line_start = src.rfind("\n", 0, ret) + 1
line_end = src.find("\n", ret)
if src[line_start:line_end].strip() != "return 64;":
   sys.exit("fixstride: unexpected line: " + src[line_start:line_end])
open(path, "w").write(src[:line_start] + BLOCK + src[line_end + 1:])
print("fixstride: stride 56 fallback installed in", path)
