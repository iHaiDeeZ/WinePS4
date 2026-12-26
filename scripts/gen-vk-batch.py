#!/usr/bin/env python3
# WinePS4: generates dlls/winevulkan/loader_batch.h, the 32-bit (WoW64) side's batching of Vulkan calls
# (v01.06). Every Unix call of a 32-bit program costs two system calls on the PS4 (the FS base is set by
# sysarch on the way in and out: the CPU's wrfsbase is off and the kernel has no user LDT), and DXVK makes
# several Vulkan calls a draw. The vkCmd* calls whose Unix thunk reads the program's data as it is (a plain
# "static void thunk32_" in vulkan_thunks.c: no conversion, nothing returned) are recorded in a buffer of the
# thread's, with copies of the arrays they point to, and sent in one Unix call when anything else is called.
# v01.58: a table of the parameters' size and the arrays' places (one short loop copies any of them) instead of a
# case for each call; 64-bit programs use it too (loader.c, the command thread).
#
#   gen-vk-batch.py <wine's dlls/winevulkan> <vk.xml> > <dlls/winevulkan/loader_batch.h>
#   gen-vk-batch.py --flat <the same> > <dlls/winevulkan/loader_flat.h>   (those without arrays: vulkan_loader.h)
#
# Array lengths come from vk.xml's "len" attributes; a call whose pointer has no simple length isn't batched.
import re
import sys
import xml.etree.ElementTree as ET

flat = sys.argv[1] == "--flat"
src, vkxml = sys.argv[-2:]
header = open(f"{src}/loader_thunks.h").read()
thunks = open(f"{src}/vulkan_thunks.c").read()

enum = re.search(r"enum unix_call\s*\{(.*?)\};", header, re.S).group(1)
codes = [re.match(r"\w+", c.strip()).group(0) for c in enum.split("\n") if c.strip().startswith("unix_")]
codes = [c for c in codes if c != "unix_count"]

structs = {}
for m in re.finditer(r"struct (\w+)_params\s*\{(.*?)\};", header, re.S):
    members = []
    for line in m.group(2).strip().split("\n"):
        line = line.strip().rstrip(";")
        mm = re.match(r"(.*?)(\w+)$", line)
        members.append((mm.group(1).strip(), mm.group(2)))
    structs[m.group(1)] = members

# plain: a void thunk32 that converts nothing (some void thunks convert into a context of their own:
# vkCmdBeginRendering, vkCmdPipelineBarrier, vkCmdPushDescriptorSetKHR' nested structures)
plain = set()
for m in re.finditer(r"static void thunk32_(\w+)\(void \*args\)\n\{(.*?)\n\}\n", thunks, re.S):
    if "convert_" not in m.group(2) and "conversion_context" not in m.group(2):
        plain.add(m.group(1))

root = ET.parse(vkxml).getroot()
commands, aliases = {}, {}
for cmd in root.iter("command"):
    if cmd.get("alias"):
        aliases[cmd.get("name")] = cmd.get("alias")
        continue
    proto = cmd.find("proto")
    if proto is None:
        continue
    params = {}
    for p in cmd.findall("param"):
        name = p.find("name")
        fixed = re.match(r"\[(\d+)\]", name.tail or "")
        # (blendConstants[4]: no "len"; v01.06-v01.57 copied one of the four)
        params[name.text] = int(fixed.group(1)) if fixed else p.get("len") or p.get("altlen")
    commands[proto.find("name").text] = params


def lengths(name):
    while name in aliases:
        name = aliases[name]
    return commands.get(name)


out = []
flats = []
skipped = []
most = 0
for code in codes:
    name = code[len("unix_"):]
    if not name.startswith("vkCmd") or name not in plain or name not in structs:
        continue
    lens = lengths(name)
    if lens is None:
        skipped.append((name, "not in vk.xml"))
        continue
    types = {n: t for t, n in structs[name]}
    copies, why = [], None
    for ctype, member in structs[name]:
        if "*" not in ctype or member == "commandBuffer":
            continue
        length = lens.get(member)
        is_void = ctype.replace("const", "").replace("*", "").strip() == "void"
        if ctype.count("*") > 1:
            why = f"{member}: pointer to pointers"
        elif length is None and is_void:
            # (template data: its size is the template's, which loader.c's batching knows itself)
            why = f"{member}: data of no length"
        elif isinstance(length, str) and not (re.fullmatch(r"\w+", length) and length in types):
            why = f"{member}: length {length!r}"
        if why:
            break
        s = f"struct {name}_params"
        elem = "1" if is_void else f"sizeof(*(({s} *)0)->{member})"
        if isinstance(length, int):
            copies.append(f"{{ offsetof({s}, {member}), 0, {length} * {elem} }}")
        elif length is None:
            copies.append(f"{{ offsetof({s}, {member}), 0, {elem} }}")
        else:
            wide = "VkDeviceSize" in types[length] or "size_t" in types[length]
            copies.append(f"{{ offsetof({s}, {member}), offsetof({s}, {length}){' | BATCH_COUNT64' if wide else ''}, {elem} }}")
    if why:
        skipped.append((name, why))
        continue
    most = max(most, len(copies))
    if not copies:
        flats.append(name)
    line = f"    {{ unix_{name}, sizeof(struct {name}_params), {len(copies)}"
    if copies:
        line += ",\n        { " + ",\n          ".join(copies) + " }"
    out.append(line + " },")

if flat:
    print("/* Generated by WinePS4's scripts/gen-vk-batch.py --flat: the calls whose parameters are all there is to")
    print(" * record (batch_table's entries with no arrays): vk_record_flat writes them where they are called. */")
    for name in flats:
        print(f"#define VK_FAST_{name} ,vk_record_flat")
    sys.exit()

print("/* Generated by WinePS4's scripts/gen-vk-batch.py from loader_thunks.h, vulkan_thunks.c and vk.xml:")
print(f" * {len(out)} vkCmd* calls recorded. Not in the table (a pointer without a plain length):")
for name, why in skipped:
    print(f" *   {name}: {why}")
print(" */")
print()
print("#define BATCH_COUNT64 0x8000  /* (the count is 64 bits wide) */")
print()
print("struct batch_array")
print("{")
print("    unsigned short pointer;  /* where in the parameters the pointer is */")
print("    unsigned short count;    /* where the count is; 0: one element (the command buffer is at 0) */")
print("    unsigned int size;       /* of an element */")
print("};")
print()
print("static const struct batch_call")
print("{")
print("    unsigned short code;")
print("    unsigned char size;    /* of the parameters */")
print("    unsigned char arrays;")
print(f"    struct batch_array array[{most}];")
print("} batch_table[] =")
print("{")
print("\n".join(out))
print("};")
print()
print("static const char *const unix_call_names[] =")
print("{")
for code in codes:
    print(f'    "{code[len("unix_"):]}",')
print("};")
