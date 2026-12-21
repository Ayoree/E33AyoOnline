"""Builds IDA-style byte signatures in the notation of e33::core::sig.

Run inside IDA (File > Script file, or idat -S"make_sig.py <target> [<target> ...]"). A target is one of:
- an address or a function name: a signature for the start of the function;
- ref:<address>: a signature that starts at an instruction with a rip-relative operand, for a global the
  instruction refers to. The script prints the rip(operand_offset, next_offset) step that resolves it.

The pattern grows one instruction at a time until it matches exactly once in .text.

Bytes that change between builds without the code changing are replaced with ??: the displacement of a rip-relative
operand and the offset of a relative call or jump. Immediates and other displacements are kept: they are what makes
the pattern specific.
"""

import re
import sys

import ida_bytes
import ida_fixup
import ida_funcs
import ida_idaapi
import ida_name
import ida_segment
import ida_ua
import idc

MAX_LENGTH = 64
MAX_REPORTED_MATCHES = 4

_text_cache = {}


def _text():
    """(start address, bytes) of .text, read once."""
    if "text" not in _text_cache:
        segment = ida_segment.get_segm_by_name(".text")
        data = ida_bytes.get_bytes(segment.start_ea, segment.end_ea - segment.start_ea)
        _text_cache["text"] = (segment.start_ea, data)
    return _text_cache["text"]


def _decode(ea):
    insn = ida_ua.insn_t()
    size = ida_ua.decode_insn(insn, ea)
    if size == 0:
        raise ValueError("cannot decode an instruction at 0x%X" % ea)
    return insn, size


def _instruction_mask(ea):
    """(size, list of bool: True where the byte must match) for the instruction at ea."""
    insn, size = _decode(ea)
    fixed = [True] * size
    for op in insn.ops:
        if op.type == ida_ua.o_void:
            break
        if op.type in (ida_ua.o_near, ida_ua.o_far) and op.offb != 0:
            # relative call, jmp, jcc: the displacement is the rest of the instruction
            for i in range(op.offb, size):
                fixed[i] = False
        elif op.type == ida_ua.o_mem and op.offb != 0:
            # rip-relative operand: a 4 byte displacement
            for i in range(op.offb, min(op.offb + 4, size)):
                fixed[i] = False
    return size, fixed


def _regex(pattern):
    parts = []
    for byte, fixed in pattern:
        parts.append(re.escape(bytes([byte])) if fixed else b".")
    return re.compile(b"".join(parts), re.DOTALL)


def _matches(pattern):
    base, data = _text()
    found = []
    for match in _regex(pattern).finditer(data):
        found.append(base + match.start())
        if len(found) >= MAX_REPORTED_MATCHES:
            break
    return found


def format_pattern(pattern):
    return " ".join("%02X" % byte if fixed else "??" for byte, fixed in pattern)


def _grow(start):
    """(pattern text, length) of the shortest unique pattern that starts at `start`."""
    pattern = []
    ea = start
    while len(pattern) < MAX_LENGTH:
        size, fixed = _instruction_mask(ea)
        if len(pattern) + size > MAX_LENGTH:
            break
        if ida_fixup.contains_fixups(ea, size):
            raise ValueError("relocated bytes at 0x%X; write this signature by hand" % ea)
        pattern.extend(zip(ida_bytes.get_bytes(ea, size), fixed))
        ea += size

        # a pattern that is mostly wildcards at the start is useless as an anchor
        if not pattern[0][1]:
            raise ValueError("the pattern at 0x%X starts with a wildcard" % start)
        if len(_matches(pattern)) == 1:
            return format_pattern(pattern), len(pattern)
    raise ValueError(
        "no unique pattern within %d bytes at 0x%X: matches %s" % (MAX_LENGTH, start, [hex(m) for m in _matches(pattern)]))


def make_signature(function_ea):
    """(pattern text, length) of the shortest unique pattern at the start of the function."""
    function = ida_funcs.get_func(function_ea)
    return _grow(function.start_ea if function else function_ea)


def make_reference_signature(instruction_ea):
    """(pattern text, length, operand_offset, next_offset, target) for the instruction's rip-relative operand."""
    insn, size = _decode(instruction_ea)
    for op in insn.ops:
        if op.type == ida_ua.o_void:
            break
        if op.type == ida_ua.o_mem and op.offb != 0:
            pattern, length = _grow(instruction_ea)
            return pattern, length, op.offb, size, op.addr
    raise ValueError("the instruction at 0x%X has no rip-relative operand" % instruction_ea)


def _resolve(argument):
    try:
        return int(argument, 0)
    except ValueError:
        ea = ida_name.get_name_ea(ida_idaapi.BADADDR, argument)
        if ea == ida_idaapi.BADADDR:
            raise ValueError("unknown name %s" % argument)
        return ea


if __name__ == "__main__":
    for argument in idc.ARGV[1:] if hasattr(idc, "ARGV") else sys.argv[1:]:
        if argument.startswith("ref:"):
            ea = _resolve(argument[4:])
            pattern, length, operand, nxt, target = make_reference_signature(ea)
            print("%s  0x%X  %d bytes  %s  rip(%d, %d) -> 0x%X" % (argument, ea, length, pattern, operand, nxt, target))
        else:
            ea = _resolve(argument)
            pattern, length = make_signature(ea)
            print("%s  0x%X  %d bytes  %s" % (argument, ea, length, pattern))
