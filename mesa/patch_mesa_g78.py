#!/usr/bin/env python3
"""Add Mali-G78 (GPU_PROD_ID 0x9202 -> PAN_PROD_ID(9,2,2)) to Mesa's Panfrost model table."""
import os, shutil, sys
P = "src/panfrost/model/pan_model.c"
src = open(P).read()
if '"G78"' in src: sys.exit("G78 already present")
if os.path.exists(P + ".pre-g78"): sys.exit("already patched")
anchor = '   VALHALL_MODEL(PAN_PROD_ID(10, 8, 7), 0, "G610",'
if src.count(anchor) != 1: sys.exit("anchor not unique")
entry = '''   /* Samsung Exynos 2100 Mali-G78 (MC14), GPU_PROD_ID 0x9202.
    * Tilebuffer sizes and rates copied from G57: UNVERIFIED for G78. */
   VALHALL_MODEL(PAN_PROD_ID(9, 2, 2), 0, "G78", "G77", MODEL_ANISO(ALL), MODEL_TB_SIZES(16384, 8192),
                                              MODEL_RATES_X(2, 4, 8,  32,  32, 8)),
'''
shutil.copy2(P, P + ".pre-g78")
open(P, "w").write(src.replace(anchor, entry + anchor))
print("patched; backup", P + ".pre-g78")
