#!/usr/bin/env python3
"""Validate the built xboxunpacker executable.

The release build is expected to be a completely static ELF: no program
interpreter and no DT_NEEDED entries.  The script parses the ELF headers
itself and also consults the system ``file`` and ``ldd`` tools so a CTest
run catches a build that unexpectedly picked up shared libraries.

With ``--allow-dynamic`` the script instead reports a dynamic executable and
requires it to be internally consistent (useful for the sanitizer build).
"""

import argparse
import os
import shutil
import struct
import subprocess
import sys

PT_LOAD = 1
PT_DYNAMIC = 2
PT_INTERP = 3
DT_NULL = 0
DT_NEEDED = 1
DT_STRTAB = 5
DT_STRSZ = 10


class CheckError(Exception):
    pass


def parse_elf(path):
    with open(path, "rb") as handle:
        data = handle.read()

    if len(data) < 64 or data[:4] != b"\x7fELF":
        raise CheckError("not an ELF file")
    elf_class = data[4]
    elf_data = data[5]
    if elf_data != 1:
        raise CheckError("only little-endian ELF files are supported")

    if elf_class == 2:
        header = struct.unpack_from("<16sHHIQQQIHHHHHH", data, 0)
        ph_format = "<IIQQQQQQ"
        ph_size = 56
    elif elf_class == 1:
        header = struct.unpack_from("<16sHHIIIIIHHHHHH", data, 0)
        ph_format = "<IIIIIIII"
        ph_size = 32
    else:
        raise CheckError("unknown ELF class %d" % elf_class)

    e_type = header[1]
    e_machine = header[2]
    e_phoff = header[5]
    e_phentsize = header[9]
    e_phnum = header[10]

    if e_phentsize < ph_size:
        raise CheckError("invalid ELF program-header size")
    if e_phoff + e_phentsize * e_phnum > len(data):
        raise CheckError("ELF program headers extend past end of file")

    loads = []
    dynamic = None
    interpreter = None
    for index in range(e_phnum):
        offset = e_phoff + index * e_phentsize
        fields = struct.unpack_from(ph_format, data, offset)
        p_type = fields[0]
        if elf_class == 2:
            p_offset, p_vaddr, p_filesz = fields[2], fields[3], fields[5]
        else:
            p_offset, p_vaddr, p_filesz = fields[1], fields[2], fields[4]
        if p_type == PT_LOAD:
            loads.append((p_vaddr, p_offset, p_filesz))
        elif p_type == PT_DYNAMIC:
            dynamic = (p_offset, p_filesz)
        elif p_type == PT_INTERP:
            end = data.find(b"\x00", p_offset)
            if end < 0:
                end = len(data)
            interpreter = data[p_offset:end].decode("utf-8", "replace")

    needed = []
    if dynamic is not None:
        dyn_offset, dyn_size = dynamic
        entry_size = 16 if elf_class == 2 else 8
        entries = []
        for offset in range(dyn_offset, dyn_offset + dyn_size, entry_size):
            if offset + entry_size > len(data):
                break
            if elf_class == 2:
                tag, value = struct.unpack_from("<qQ", data, offset)
            else:
                tag, value = struct.unpack_from("<iI", data, offset)
            if tag == DT_NULL:
                break
            entries.append((tag, value))
        strtab = next((value for tag, value in entries if tag == DT_STRTAB),
                      None)
        strsz = next((value for tag, value in entries if tag == DT_STRSZ), 0)
        needed_indexes = [value for tag, value in entries if tag == DT_NEEDED]
        if needed_indexes and strtab is not None:
            file_offset = None
            for vaddr, p_offset, filesz in loads:
                if vaddr <= strtab < vaddr + filesz:
                    file_offset = p_offset + (strtab - vaddr)
                    break
            if file_offset is not None:
                strings = data[file_offset:file_offset + strsz]
                for index in needed_indexes:
                    end = strings.find(b"\x00", index)
                    if end < 0:
                        end = len(strings)
                    needed.append(strings[index:end].decode("utf-8",
                                                            "replace"))

    description = "%s, %s" % (
        "64-bit" if elf_class == 2 else "32-bit",
        {
            3: "x86",
            40: "ARM",
            62: "x86-64",
            183: "AArch64",
            243: "RISC-V",
        }.get(e_machine, "machine %d" % e_machine),
    )
    if e_type == 2:
        kind = "ET_EXEC"
    elif e_type == 3:
        kind = "ET_DYN"
    else:
        kind = "e_type %d" % e_type
    return {
        "description": description,
        "type": kind,
        "interpreter": interpreter,
        "needed": needed,
        "has_dynamic": dynamic is not None,
    }


def run_tool(argv):
    try:
        return subprocess.run(argv, stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, text=True,
                              timeout=60, check=False)
    except (OSError, subprocess.SubprocessError) as exc:
        raise CheckError("cannot run %s: %s" % (argv[0], exc))


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", required=True,
                        help="path to the xboxunpacker executable")
    parser.add_argument("--allow-dynamic", action="store_true",
                        help="accept a dynamic executable (sanitizer builds)")
    args = parser.parse_args(argv)

    binary = os.path.realpath(args.binary)
    if not os.path.isfile(binary):
        sys.stderr.write("FAIL: no such file: %s\n" % binary)
        return 2
    if not os.access(binary, os.X_OK):
        sys.stderr.write("FAIL: not executable: %s\n" % binary)
        return 1

    for tool in ("file", "ldd"):
        if shutil.which(tool) is None:
            sys.stderr.write("FAIL: required tool not found: %s\n" % tool)
            return 1

    try:
        elf = parse_elf(binary)
    except (OSError, CheckError, struct.error) as exc:
        sys.stderr.write("FAIL: %s\n" % exc)
        return 1

    file_result = run_tool(["file", "-b", binary])
    file_text = file_result.stdout.strip()
    ldd_result = run_tool(["ldd", binary])
    ldd_text = ldd_result.stdout.strip()

    print("ELF:        %s (%s)" % (elf["description"], elf["type"]))
    print("Interpreter: %s" % (elf["interpreter"] or "none"))
    print("NEEDED:     %s" % (", ".join(elf["needed"]) or "none"))
    print("Dynamic:    %s" % ("yes" if elf["has_dynamic"] else "no"))
    print("file:       %s" % file_text)
    print("ldd:        %s" % (ldd_text.replace("\n", "\n            ") or
                               "(no output)"))

    if args.allow_dynamic:
        if elf["interpreter"] is None and not elf["needed"]:
            print("OK: static ELF accepted by --allow-dynamic")
        else:
            print("OK: dynamic ELF accepted by --allow-dynamic")
        return 0

    errors = []
    if elf["interpreter"] is not None:
        errors.append("ELF has a program interpreter (%s)" % elf["interpreter"])
    if elf["needed"]:
        errors.append("ELF has DT_NEEDED entries: %s" % ", ".join(elf["needed"]))
    lowered = file_text.lower()
    if "statically linked" not in lowered and "static-pie linked" not in lowered:
        errors.append("file does not report a statically linked executable")
    if ldd_result.returncode == 0:
        errors.append("ldd reported shared libraries for the executable")
    elif ("not a dynamic executable" not in ldd_text.lower() and
          "statically linked" not in ldd_text.lower()):
        errors.append("ldd output does not indicate a static executable")

    if errors:
        for message in errors:
            sys.stderr.write("FAIL: %s\n" % message)
        return 1
    print("OK: static ELF with no interpreter and no shared-library "
          "dependencies")
    return 0


if __name__ == "__main__":
    sys.exit(main())