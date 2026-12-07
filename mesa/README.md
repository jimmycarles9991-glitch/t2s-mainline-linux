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
