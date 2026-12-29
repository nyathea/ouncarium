#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Write the table by which convert/decode.cpp knows an instruction.

Kernarium's converter (tools/aot/rewrite.py in its tree) looks a word up in a table of all
encodings and decides by its class, its name and its feature. convert/ is the same in C++ and
needs only what that comes to: one kind for each way to convert (convert/decode.hpp), and
`step` for the rest.

    tools/make-a64-table.py KERNARIUM OUTPUT
"""
import pathlib
import sys

sys.dont_write_bytecode = True
sys.path.insert(0, str(pathlib.Path(sys.argv[1]) / "tools" / "aot"))
import a64decode  # noqa: E402
import rewrite as R  # noqa: E402

BY_CLASS = {
    "compbranch": "compare_branch", "testbranch": "test_branch",
    "ldst_pos": "access", "ldst_unscaled": "access_unscaled",
    "ldst_immpre": "access_pre", "ldst_immpost": "access_post",
    "ldst_regoff": "access_register", "loadlit": "literal",
    "ldstpair_off": "pair", "ldstnapair_offs": "pair",
    "ldstpair_pre": "pair_pre", "ldstpair_post": "pair_post",
    "asisdlse": "structures", "asisdlsep": "structures_post",
    "asisdlso": "structure", "asisdlsop": "structure_post",
}


def kind(e: a64decode.Encoding) -> str:
    cls, name, feature = e.decode_class, e.mnemonic, e.feature
    if name == "UNALLOCATED":
        return "step"
    if cls == "branch_imm":
        return "call" if name == "BL" else "branch"
    if cls == "condbranch":
        return "condition_branch" if name in ("B", "BC") else "step"
    if cls in ("compbranch", "testbranch"):
        return BY_CLASS[cls]
    if cls == "branch_reg":
        return {"BR": "jump_register", "BLR": "call_register", "RET": "ret"}.get(name, "step")
    if cls == "exception":
        return "system_call" if name == "SVC" else "step"
    if cls == "pcreladdr":
        return "address_page" if name == "ADRP" else "address"
    if cls in R.MEM_CLASSES:
        return BY_CLASS[cls] if feature in R.MEM_FEATURES else "step"
    if cls in R.SIMD_STRUCT_CLASSES:
        return BY_CLASS[cls] if feature == "FEAT_AdvSIMD" else "step"
    if cls == "systemmove":
        return "system_register"
    if cls == "barriers":
        return "barrier" if name == "DMB" else "step"
    if cls == "ldstexclr" and feature == "baseline":
        return "exclusive"
    if cls == "ldstord" and feature == "baseline":
        return "ordered"
    if cls in ("memop", "comswap") and feature == "FEAT_LSE":
        return "atomic"
    if cls == "memcms" and feature == "FEAT_MOPS":
        return "memory_copy"
    if cls in R.BASE_COPY_CLASSES:
        return cls if feature == "baseline" else "step"
    if cls == "dp_1src":
        return cls if feature == "baseline" and name in R.DP1_ALLOWED else "step"
    if cls == "dp_2src":
        return cls if feature in ("baseline", "FEAT_CRC32") and name in R.DP2_ALLOWED else "step"
    if cls in R.FLOAT_CLASSES and feature in R.FP_FEATURES:
        return "floatcmp" if cls == "floatcmp" else "vector"
    if cls in ("float2int", "float2fix") and feature in R.FP_FEATURES:
        return cls
    if cls in R.DOT_CLASSES and feature == "FEAT_DotProd" and name in ("SDOT", "UDOT"):
        return "dot"
    if cls in R.SIMD_CLASSES and feature in R.SIMD_FEATURES:
        return "insert" if cls == "asimdins" else "vector"
    return "step"


def main() -> None:
    decoder = a64decode.Decoder(a64decode.DEFAULT_TABLE)
    # In the order in which it tries them.
    rows = [e for mask in decoder._masks for found in decoder._by_mask[mask].values()
            for e in found]
    forms = sorted(R._RESERVED_FORMS)
    kinds = [kind(e) for e in rows]
    kept = []
    for at, e in enumerate(rows):
        # What only steps matters where it hides a later one.
        if kinds[at] != "step" or any(
                kinds[later] != "step" and
                not (e.value ^ other.value) & e.mask & other.mask
                for later, other in enumerate(rows[at + 1:], at + 1)):
            kept.append((e, kinds[at]))
    out = ["// SPDX-License-Identifier: GPL-2.0-or-later",
           "// Made by tools/make-a64-table.py.",
           "constexpr Form reserved_forms[] = {"]
    first = {}
    count = 0
    for name in forms:
        first[name] = (count, len(R._RESERVED_FORMS[name]))
        for mask, value in R._RESERVED_FORMS[name]:
            out.append(f"\t{{{mask:#010x}, {value:#010x}}},")
            count += 1
    out += ["};", "", "constexpr Row rows[] = {"]
    for e, name in kept:
        if len(e.constraints) > 3:
            sys.exit(f"{e.name} has more conditions than a row can hold")
        at, length = first.get(e.decode_class, (0, 0))
        conditions = ", ".join(
            f"{{{((1 << width) - 1 & care) << lsb:#x}, {pattern << lsb:#x}}}"
            for lsb, width, care, pattern in e.constraints)
        out.append(f"\t{{{e.mask:#010x}, {e.value:#010x}, Kind::{name}, {at}, {length}, "
                   f"{len(e.constraints)}, {{{conditions}}}}},")
    out += ["};", ""]
    pathlib.Path(sys.argv[2]).write_text("\n".join(out))


main()
