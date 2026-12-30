# Mali-G57 / MT6833 (Poco M4 Pro 5G) — on-device patch notes

Not linked from README on purpose. This branch makes Droidmony 0.2.0 boot on a
Poco M4 Pro 5G (MediaTek MT6833P, Mali-G57 MC2, kernel 5.10 FrostKernel) by
undoing three kernel quirks:

- `/dev/mali0` is a job-manager (JM) kbase driver without the command-stream
  queue the display composer (`drivers/link.h` + `drivers/display/composer.cc`)
  waits for. When `kb_start()` is refused (step >= 2) the composer falls back to
  userspace eventfd fences signalled by `seq_done()`.
- The kernel reads stride-64 `base_jd_atom` structs with a leading `seq_nr`, so
  PanVK's v2 atoms land shifted and every job fails `JOB_CONFIG_FAULT`. The
  `fixstride.py` hook forces stride 56 after checking a probe atom echoes back.
- dma-buf imports are not CPU-coherent and the kernel drops `COHERENT_SYSTEM`.
  `fixsync.py` + `fixflush.py` issue `KBASE_IOCTL_MEM_SYNC` clean/invalidate
  around submits, and the ICD null-guards `vkGetSemaphoreFdKHR`.

`fixalloc.py` and `fixion.py` are experimental experiments from the same port
(GPU VA cookie / `/dev/ion` allocation paths). The last known-good combination
on the phone was stride + sync + flush only; including the experimental hooks
may make rendering worse.

## Using it on an existing install (no full rebuild)

The patched binaries are built by GitHub Actions on this branch. Build the APK
(`sh build.sh all`, or fork CI artifact) once, then on a rooted phone with the
Droidmony app installed (adapt the two paths below first):

```sh
# 1. unpack the built APK
unzip -q droidmony.apk -d dm
tar -xzf dm/assets/msh.bin -C dm/root
# 2. stop the container, then copy the patched pieces into container d1
R=/data/data/moe.n4tsu.ash/files/d1/root
cp dm/root/vendor/lib64/libdisplay_composer_vdi_impl.z.so $R/vendor/lib64/
cp dm/root/vendor/lib64/passthrough/vulkan.mali.so $R/vendor/lib64/passthrough/
cp dm/root/vendor/lib64/passthrough/vulkan.msh.so  $R/vendor/lib64/passthrough/
chown u0_a350:u0_a350 $R/vendor/lib64/libdisplay_composer_vdi_impl.z.so \
  $R/vendor/lib64/passthrough/vulkan.mali.so $R/vendor/lib64/passthrough/vulkan.msh.so
chmod 711 $R/vendor/lib64/libdisplay_composer_vdi_impl.z.so \
  $R/vendor/lib64/passthrough/vulkan.mali.so $R/vendor/lib64/passthrough/vulkan.msh.so
# 3. start container d1 again
```

Watch `root/data/log/mesa.log` in the container: a healthy boot logs
`JM stride 64 is not v2 on this kernel, stride 56` and no `JM atom ... failed`.

Known state: the launcher boots and animates at ~10–40 fps, but textures
uploaded from CPU memory (app icons, wallpaper, widget images) can stay black
or speckled. That last part is an MT6833 kbase memory-aliasing quirk that is
still being investigated; report it upstream with the meson/probe notes.
