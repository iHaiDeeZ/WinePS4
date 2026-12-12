#!/usr/bin/env python3
"""Outline of PS4 (GCN gfx7, Sea Islands) shader code from the GPU hang recorder's /data/Crema/gpu/flight/code.bin:
each instruction's format and opcode, with names for control flow (backward branches marked), memory, waits,
messages, exports and interpolation. LLVM disassembles only gfx8 and later, so this is what reads a PS4 shader.

usage: gcn7-outline.py code.bin [va ...]
  no va: lists the recorded addresses. A va inside a record (a RADV epilog after a shader) is read from the newest
  record covering it. Shader addresses come from gpu-hang.txt: SPI_SHADER_PGM_LO_* << 8 (0x44 is the high byte),
  a vertex prolog's main VS from SPI_SHADER_USER_DATA_VS_2/3, a PS epilog from the s_setpc's user SGPR.

code.bin records: u32 'DMEM' (0x4d454d44), u32 length, u64 va, then the bytes (ac_ps4_drm.c)."""
import struct
import sys

SOPP = {0: 's_nop', 1: 's_endpgm', 2: 's_branch', 4: 's_cbranch_scc0', 5: 's_cbranch_scc1', 6: 's_cbranch_vccz',
        7: 's_cbranch_vccnz', 8: 's_cbranch_execz', 9: 's_cbranch_execnz', 10: 's_barrier', 11: 's_setkill',
        12: 's_waitcnt', 13: 's_sethalt', 14: 's_sleep', 15: 's_setprio', 16: 's_sendmsg', 17: 's_sendmsghalt',
        18: 's_trap', 19: 's_icache_inv', 31: 's_code_end (padding)'}
SOP1 = {3: 's_mov_b32', 4: 's_mov_b64', 32: 's_setpc_b64 (jump)', 33: 's_swappc_b64 (call)', 34: 's_rfe_b64',
        36: 's_and_saveexec_b64', 37: 's_or_saveexec_b64', 31: 's_getpc_b64'}
SMRD = {0: 's_load_dword', 1: 's_load_dwordx2', 2: 's_load_dwordx4', 3: 's_load_dwordx8', 4: 's_load_dwordx16',
        8: 's_buffer_load_dword', 9: 's_buffer_load_dwordx2', 10: 's_buffer_load_dwordx4', 11: 's_buffer_load_dwordx8',
        12: 's_buffer_load_dwordx16', 0x1d: 's_dcache_inv_vol', 0x1e: 's_memtime', 0x1f: 's_dcache_inv'}
MIMG = {0: 'image_load', 1: 'image_load_mip', 8: 'image_store', 9: 'image_store_mip', 14: 'image_get_resinfo',
        15: 'image_atomic_swap', 16: 'image_atomic_cmpswap', 17: 'image_atomic_add', 18: 'image_atomic_sub',
        20: 'image_atomic_smin', 21: 'image_atomic_umin', 22: 'image_atomic_smax', 23: 'image_atomic_umax',
        24: 'image_atomic_and', 25: 'image_atomic_or', 26: 'image_atomic_xor', 27: 'image_atomic_inc',
        28: 'image_atomic_dec', 0x20: 'image_sample', 0x22: 'image_sample_d', 0x24: 'image_sample_l',
        0x25: 'image_sample_b', 0x27: 'image_sample_lz', 0x28: 'image_sample_c', 0x2c: 'image_sample_c_l',
        0x2f: 'image_sample_c_lz', 0x40: 'image_gather4', 0x60: 'image_get_lod'}
MUBUF = {0: 'buffer_load_format_x', 1: 'buffer_load_format_xy', 2: 'buffer_load_format_xyz',
         3: 'buffer_load_format_xyzw', 4: 'buffer_store_format_x', 5: 'buffer_store_format_xy',
         6: 'buffer_store_format_xyz', 7: 'buffer_store_format_xyzw', 8: 'buffer_load_ubyte', 12: 'buffer_load_dword',
         13: 'buffer_load_dwordx2', 14: 'buffer_load_dwordx4', 15: 'buffer_load_dwordx3', 0x18: 'buffer_store_byte',
         0x1a: 'buffer_store_short', 0x1c: 'buffer_store_dword', 0x1d: 'buffer_store_dwordx2',
         0x1e: 'buffer_store_dwordx4', 0x1f: 'buffer_store_dwordx3', 0x30: 'buffer_atomic_swap',
         0x31: 'buffer_atomic_cmpswap', 0x32: 'buffer_atomic_add', 0x33: 'buffer_atomic_sub',
         0x3a: 'buffer_atomic_or', 0x3c: 'buffer_atomic_inc', 0x3d: 'buffer_atomic_dec',
         0x70: 'buffer_wbinvl1_sc', 0x71: 'buffer_wbinvl1'}
DS = {13: 'ds_write_b32', 14: 'ds_write2_b32', 0x36: 'ds_read_b32', 0x37: 'ds_read2_b32', 0x3d: 'ds_consume',
      0x3e: 'ds_append', 0x19: 'ds_gws_init', 0x1a: 'ds_gws_sema_v', 0x1b: 'ds_gws_sema_br',
      0x1c: 'ds_gws_sema_p', 0x1d: 'ds_gws_barrier', 0x35: 'ds_swizzle_b32', 0x3f: 'ds_ordered_count'}
VINTRP = {0: 'v_interp_p1_f32', 1: 'v_interp_p2_f32', 2: 'v_interp_mov_f32'}
MSG = {1: 'interrupt', 2: 'gs', 3: 'gs_done', 15: 'sysmsg'}


def outline(words, base, limit=4096):
    """[(pc, text)] up to s_endpgm, a jump (s_setpc) or limit instructions"""
    out = []
    i = 0
    while i < len(words) and len(out) < limit:
        w = words[i]
        pc = base + i * 4
        n = 1
        if (w >> 23) == 0x17F:          # SOPP
            op = (w >> 16) & 0x7f
            simm = w & 0xffff
            name = SOPP.get(op, f'sopp_{op}')
            if op in (2, 4, 5, 6, 7, 8, 9):
                off = simm - 0x10000 if simm & 0x8000 else simm
                txt = f'{name} -> {pc + 4 + off * 4:#x}' + ('   BACKWARD (a loop)' if off < 0 else '')
            elif op == 12:
                txt = f's_waitcnt vmcnt({simm & 0xf}) expcnt({(simm >> 4) & 7}) lgkmcnt({(simm >> 8) & 0x1f})'
            elif op in (16, 17):
                txt = f'{name} {MSG.get(simm & 0xf, simm & 0xf)} (simm {simm:#x})'
            else:
                txt = name if op in (0, 1, 31) else f'{name} {simm:#x}'
        elif (w >> 23) == 0x17D:        # SOP1
            op = (w >> 8) & 0xff
            n += (w & 0xff) == 255
            txt = f'{SOP1.get(op, f"sop1 op{op}")} s{(w >> 16) & 0x7f}, src {w & 0xff}'
        elif (w >> 23) == 0x17E:        # SOPC
            n += ((w & 0xff) == 255) or (((w >> 8) & 0xff) == 255)
            txt = f'sopc op{(w >> 16) & 0x7f}'
        elif (w >> 28) == 0xB:          # SOPK
            op = (w >> 23) & 0x1f
            n += op == 21               # s_setreg_imm32_b32
            txt = f'sopk op{op} simm {w & 0xffff:#x}' if op else f's_movk_i32 s{(w >> 16) & 0x7f}, {w & 0xffff:#x}'
        elif (w >> 27) == 0x18:         # SMRD (gfx7: 32-bit literal offset when offset 255 and not imm)
            op = (w >> 22) & 0x1f
            imm = (w >> 8) & 1
            n += (not imm) and (w & 0xff) == 255
            txt = (f'{SMRD.get(op, f"smrd_{op}")} s{(w >> 15) & 0x7f} <- [s{((w >> 9) & 0x3f) * 2}] '
                   f'{"dword offset" if imm else "offset sgpr/literal"} {w & 0xff:#x}')
        elif (w >> 30) == 2:            # SOP2
            n += ((w & 0xff) == 255) or (((w >> 8) & 0xff) == 255)
            txt = f'sop2 op{(w >> 23) & 0x7f}'
        elif (w >> 25) == 0x3F:         # VOP1 (before VOP2: both have bit 31 clear)
            n += (w & 0x1ff) == 255
            txt = f'vop1 op{(w >> 9) & 0xff}'
        elif (w >> 25) == 0x3E:         # VOPC
            n += (w & 0x1ff) == 255
            txt = f'vopc op{(w >> 17) & 0xff}'
        elif (w >> 31) == 0:            # VOP2 (v_madmk/v_madak: op 32/33 always carry a literal)
            op = (w >> 25) & 0x3f
            n += ((w & 0x1ff) == 255) or op in (32, 33)
            txt = f'vop2 op{op}'
        else:
            f6 = w >> 26
            n = 2
            w1 = words[i + 1] if i + 1 < len(words) else 0
            if f6 == 0x34:
                txt = f'vop3 op{(w >> 17) & 0x1ff}'
            elif f6 == 0x32:
                n = 1
                op = (w >> 16) & 3
                txt = f'{VINTRP.get(op, "vintrp")} attr{(w >> 10) & 0x3f}.{"xyzw"[(w >> 8) & 3]}'
            elif f6 == 0x36:
                op = (w >> 18) & 0xff
                txt = DS.get(op, f'ds_op{op}')
            elif f6 == 0x38:
                op = (w >> 18) & 0x7f
                txt = f'{MUBUF.get(op, f"buffer_op{op}")}{" glc" if (w >> 14) & 1 else ""} srsrc s{((w1 >> 16) & 0x1f) * 4}'
            elif f6 == 0x3A:
                op = (w >> 16) & 7
                txt = f'tbuffer_{"load" if op < 4 else "store"}_format op{op}'
            elif f6 == 0x3C:
                op = (w >> 18) & 0x7f
                txt = (f'{MIMG.get(op, f"image_op{op:#x}")}{" glc" if (w >> 13) & 1 else ""} dmask {(w >> 8) & 0xf:#x} '
                       f'srsrc s{((w1 >> 16) & 0x1f) * 4}')
            elif f6 == 0x3E:
                tgt = (w >> 4) & 0x3f
                tname = (f'mrt{tgt}' if tgt < 8 else 'mrtz' if tgt == 8 else 'null' if tgt == 9 else
                         f'pos{tgt - 12}' if 12 <= tgt < 16 else f'param{tgt - 32}' if tgt >= 32 else f'target{tgt}')
                txt = (f'exp {tname} en {w & 0xf:#x}{" compr" if (w >> 10) & 1 else ""}'
                       f'{" done" if (w >> 11) & 1 else ""}{" vm" if (w >> 12) & 1 else ""}')
            elif f6 == 0x37:
                op = (w >> 18) & 0x7f
                txt = f'flat_op{op:#x}{" (atomic)" if op >= 0x30 else " (store)" if 0x18 <= op < 0x20 else ""}'
            else:
                n = 1
                txt = f'?? {w:#010x}'
        out.append((pc, txt))
        if txt == 's_endpgm' or txt.startswith('s_setpc_b64'):
            break
        i += n
    return out


def records(path):
    data = open(path, 'rb').read()
    recs = []
    off = 0
    while off + 16 <= len(data):
        magic, length, va = struct.unpack_from('<IIQ', data, off)
        if magic != 0x4d454d44:
            print(f'not a record at offset {off}: stopping')
            break
        recs.append((va, data[off + 16: off + 16 + length]))
        off += 16 + length
    return recs


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    recs = records(sys.argv[1])
    if len(sys.argv) == 2:
        for va, code in sorted(recs):
            print(f'{va:#x} {len(code)} bytes')
        return
    for a in sys.argv[2:]:
        target = int(a, 16)
        for va, code in reversed(recs):  # the newest record covering it
            if va <= target < va + len(code):
                skip = target - va
                words = struct.unpack_from(f'<{(len(code) - skip) // 4}I', code, skip)
                lines = outline(words, target)
                print(f'== {target:#x}: {len(lines)} instructions (record at {va:#x})')
                for pc, txt in lines:
                    print(f'  {pc:#x}: {txt}')
                break
        else:
            print(f'== {target:#x}: not in code.bin')


if __name__ == '__main__':
    main()
