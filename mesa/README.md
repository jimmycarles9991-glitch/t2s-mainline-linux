# Mesa patch

`patch_mesa_g78.py` adds the Samsung Exynos 2100 Mali-G78 (GPU_PROD_ID
0x9202, PAN_PROD_ID(9,2,2)) to Mesa's Panfrost model table
(`src/panfrost/model/pan_model.c`). Developed against Mesa 26.2.4.

Usage, from the root of your Mesa checkout:

```sh
python3 /path/to/t2s-mainline-linux/mesa/patch_mesa_g78.py
# then build Mesa for arm64 (Panfrost) as usual, e.g.:
# meson setup build --cross-file <your cross file> -Dplatforms=wayland -Dgallium-drivers=panfrost
# ninja -C build
```

The script backs up `pan_model.c` to `pan_model.c.pre-g78`, refuses to run
twice, and requires the G610 anchor line to be unique — if it exits with
"anchor not unique" your Mesa version differs from 26.2.4. Note the
tilebuffer sizes/rates in the G78 entry are copied from the G57 model and
are unverified for the G78 (see the comment in the script).

Only this patch lives in the repo; the full Mesa tree is not vendored.

## Phone install (GPU compositing + apps)

The prebuilt payload in `artifacts/mesa-g78.tgz` (custom build of
Mesa 26.2.x with the patch above) is installed to `/opt/mesa-g78`
by `tools/pushroot.sh` after the rootfs push, and the session env
in `rootfs/rootfs.sh.in` points GL/EGL/GBM at it
(`~alarm/.config/environment.d/mesa-g78.conf`):

    LD_LIBRARY_PATH=/opt/mesa-g78/lib
    LIBGL_DRIVERS_PATH=/opt/mesa-g78/lib/dri
    GBM_BACKENDS_PATH=/opt/mesa-g78/lib/gbm
    __EGL_VENDOR_LIBRARY_FILENAMES=/opt/mesa-g78/share/glvnd/egl_vendor.d/50_mesa.json

With that env, GL apps render on Mali-G78 (Panfrost) and GNOME
composites via Mesa kmsro (render on panfrost, scanout on
DECON/simpledrm). Stock Arch Mesa has no Mali-G78 model and
falls back to llvmpipe.
