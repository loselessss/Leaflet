"""Shared scene input and native calls for the DX12 prototype."""
from collections import Counter
import ctypes
from dataclasses import dataclass
import struct

AA_MODES = ("averaged", "per-sample", "scanline", "auto")

@dataclass
class Command:
    kind: int
    args: tuple
    transform: tuple
    bounds: tuple | None
    end: int | None
    opcode: int
    rect: tuple | None


class Packet:
    def __init__(self, data):
        self.data = data
        self.offset = 8

    def read(self, layout):
        values = struct.unpack_from("<" + layout, self.data, self.offset)
        self.offset += struct.calcsize("<" + layout)
        return values[0] if len(values) == 1 else values

    def take(self, size):
        start = self.offset
        self.offset += size
        if self.offset > len(self.data):
            raise ValueError("Truncated Rust scene packet")
        return self.data[start:self.offset]

    def optional(self, layout):
        return self.read(layout) if self.read("B") else None


def unpack_scene(data):
    packet = Packet(data)
    resources = []
    for _ in range(packet.read("Q")):
        kind, size = packet.read("IQ")
        raw = packet.take(size)
        resources.append(raw if kind == 0 else None)
        if kind in (1, 3, 5, 7):
            packet.take({1: 12, 3: 16, 5: 8, 7: 48}[kind])
        if kind == 6:
            packet.take(12)
            packet.optional("I")
            packet.optional("I")
            packet.take(4)

    commands = []
    for _ in range(packet.read("Q")):
        kind = packet.read("I")
        args = ()
        if kind == 0:
            path = packet.read("I")
            fill = packet.optional("I")
            stroke = packet.optional("I")
            packet.take(8)
            if packet.read("B"):
                packet.take(32)
                packet.take(packet.read("Q") * 8)
            even_odd, _, _, _ = packet.read("4B")
            args = path, fill, stroke, even_odd
        elif kind == 1:
            args = packet.read("IB")
        elif kind == 2:
            packet.take(12)
            if packet.read("B"):
                packet.take(32)
                packet.take(packet.read("Q") * 8)
        elif kind == 3:
            packet.take(13)
        elif kind in (4, 5):
            packet.take(36 if kind == 4 else 52)
            packet.take(packet.read("Q") * 12 + 1)
        elif kind == 6:
            args = packet.read("dIBB")
        elif kind == 8:
            packet.take(37)
        elif kind == 9:
            packet.take(packet.read("Q") * 8)
        elif kind == 11:
            packet.take(packet.read("Q") * 52 + 5)
        elif kind == 12:
            packet.take(5)
        elif kind == 13:
            packet.take(4)
        elif kind == 16:
            packet.take(36)
        elif kind not in (7, 10, 14, 15):
            raise ValueError(f"Unknown scene operation {kind}")
        transform = packet.read("6d")
        bounds = packet.optional("4d")
        end = packet.optional("I")
        packet.optional("I")
        _, opcode = packet.read("II")
        rect = packet.optional("4d")
        commands.append(Command(kind, args, transform, bounds, end, opcode, rect))
    packet.take(16)
    if packet.offset != len(data):
        raise ValueError("Unsupported compiled scene format")
    return resources, commands


def path_commands(raw):
    offset = 0
    tags = {1: ("move", 2), 2: ("line", 2), 3: ("cubic", 6), 4: ("close", 0)}
    while offset < len(raw):
        name, count = tags[raw[offset]]
        offset += 1
        values = struct.unpack_from("<" + "d" * count, raw, offset)
        offset += count * 8
        yield name, *values


def build_inputs(surface, resources, commands, first, last):
    payload = bytearray(struct.pack("<I", last - first))
    draws = []
    paths = {}
    stack = []
    counts = Counter()

    def obtain(path, even_odd):
        if surface is None:
            return None
        key = path, even_odd
        if key not in paths:
            paths[key] = surface.create_path(path_commands(resources[path]), even_odd=even_odd)
        return paths[key]

    for cmd in commands[first:last]:
        raw = b""
        value = 0
        even_odd = 0
        if cmd.kind == 0:
            path, value, stroke, even_odd = cmd.args
            if value is None or stroke is not None:
                raise ValueError("The prototype requires fill-only paths")
            raw = resources[path]
            kind = 0
            draws.append(("path", obtain(path, even_odd), value, None, 0, cmd.transform, None))
            counts["path_fills"] += 1
        elif cmd.kind == 1:
            path, even_odd = cmd.args
            raw = resources[path]
            kind = 1
            if cmd.opcode == 19:
                draws.append(("rect_clip_push", None, cmd.transform, cmd.rect))
                stack.append("rect_clip_pop")
                counts["rect_clips"] += 1
            elif cmd.opcode == 8:
                draws.append(("clip_group_push", obtain(path, even_odd), cmd.transform))
                stack.append("clip_group_pop")
                counts["curve_clip_groups"] += 1
            else:
                raise ValueError("Unsupported clip in the benchmark span")
        elif cmd.kind == 6:
            opacity, blend, isolated, knockout = cmd.args
            if blend or knockout:
                raise ValueError("The prototype supports Normal blending without knockout")
            value = struct.unpack("<I", struct.pack("<f", opacity))[0]
            kind = 3 if isolated else 4
            draws.append(("composite_push", blend, opacity, knockout, isolated))
            stack.append("composite_pop")
            counts["groups"] += 1
            if opacity < 1:
                counts["fractional_opacity_groups"] += 1
        elif cmd.kind in (7, 10):
            kind = 5 if cmd.kind == 7 else 2
            draws.append((stack.pop(), None))
        else:
            raise ValueError(f"Unsupported operation {cmd.kind} in the benchmark span")
        payload.extend(struct.pack("<III6fI", kind, value, even_odd, *cmd.transform, len(raw)))
        payload.extend(raw)
    if stack or not counts["curve_clip_groups"] or not counts["fractional_opacity_groups"]:
        raise ValueError("Select a balanced span containing clip and transparency groups")
    return payload, draws, counts


class Timing(ctypes.Structure):
    _fields_ = [(name, ctypes.c_double) for name in
                ("submit_ms", "completed_ms", "bin_gpu_ms", "draw_gpu_ms")]


def load_dx12(dll, payload, width, height):
    library = ctypes.CDLL(str(dll))
    library.leaflet_dx12_open.argtypes = [
        ctypes.c_void_p, ctypes.c_size_t, ctypes.c_uint32, ctypes.c_uint32,
        ctypes.c_void_p, ctypes.c_size_t, ctypes.POINTER(ctypes.c_uint64),
    ]
    library.leaflet_dx12_open.restype = ctypes.c_void_p
    library.leaflet_dx12_render.argtypes = [
        ctypes.c_void_p, ctypes.c_float, ctypes.c_float, ctypes.c_float, ctypes.c_uint32,
        ctypes.c_uint32, ctypes.c_void_p, ctypes.c_size_t, ctypes.POINTER(Timing),
    ]
    library.leaflet_dx12_render.restype = ctypes.c_int
    library.leaflet_dx12_close.argtypes = [ctypes.c_void_p]
    library.leaflet_dx12_close.restype = None
    data = (ctypes.c_ubyte * len(payload)).from_buffer(payload)
    adapter = ctypes.create_string_buffer(256)
    profile = (ctypes.c_uint64 * 3)()
    handle = library.leaflet_dx12_open(data, len(payload), width, height, adapter, len(adapter), profile)
    if not handle:
        raise RuntimeError("DX12 experiment could not initialize")
    return library, handle, adapter.value.decode("utf-8"), {
        "selected": "advanced-paint" if profile[0] == 4 else AA_MODES[profile[0]], "estimate_us": profile[1] / 1000,
        "decode_flatten_ms": profile[2] / 1_000_000,
    }
