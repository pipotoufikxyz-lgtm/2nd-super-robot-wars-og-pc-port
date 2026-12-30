"""make_atrac_reg.py <flashATRAC.pic>: write spu_ext/atrac/atrac_reg.c, which registers the lifted ATRAC3 decoder.

The output contains firmware bytes from your own PS3 update. Never commit it.
"""
import os, sys

OFFSET, SIZE, BASE = 0x110, 0x5440, 0x90  # the code inside the .pic file, and its SPU address
code = open(sys.argv[1], "rb").read()[OFFSET:OFFSET + SIZE]
assert len(code) == SIZE and code[:4] == bytes((66, 0, 76, 2)), "not the expected flashATRAC.pic"
out = os.path.join(os.path.dirname(os.path.abspath(__file__)), "spu_ext", "atrac", "atrac_reg.c")
if len(sys.argv) > 2:
    out = sys.argv[2]
with open(out, "w", newline="\n") as f:
    f.write('#include "spu_recomp.h"\n#include <stdlib.h>\nextern void spu_begin_image(int);\n'
            "extern int spu_overlay_register_content_reloc(const uint8_t*, uint32_t, uint32_t, int);\n"
            "static const uint8_t code[%d]={%s};\n" % (SIZE, ",".join(map(str, code))) +
            '__attribute__((constructor)) static void reg(void)\n{ if (getenv("ATRAC_LIFT_OFF")) return;\n'
            "  spu_begin_image(7); atrac_spu_recomp_register(); spu_begin_image(0);\n"
            "  spu_overlay_register_content_reloc(code, sizeof code, 0x%x, 7); }\n" % BASE)