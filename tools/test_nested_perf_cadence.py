#!/usr/bin/env python3
"""Exercise production actor->component gates in their actual nested call order."""
import ctypes
import tempfile
from pathlib import Path

from test_acnh_perf_hooks import build_shared_lib, Cpu, wr32, wr64, wrf32


def run():
    with tempfile.TemporaryDirectory(prefix="acnh-nested-cadence-") as td:
        lib = build_shared_lib(Path(td))
        mem = (ctypes.c_uint8 * 0x200000)()
        ptr = ctypes.addressof(mem)
        c = Cpu()
        c.mem = ptr
        # Opposite actor/component residues reproduce permanently starved callbacks.
        actor, xf = 0x71000, 0x71400
        for target, depth, cadence, label in (
            (0x01033300, -120.0, 3, "visible LocalWind"),
            (0x0102FB80, 100.0, 5, "behind-camera Clock"),
        ):
            for offset in range(cadence):
                lib.mock_reset()
                lib.acnh_perf_init()
                lib.mock_enable_actor_stagger(True)
                lib.mock_enable_comp_vtable(True)
                comp = 0x70000 + offset * 0x40
                wr64(mem, comp + 0x48, actor)
                wr32(mem, actor + 0x150, 1)
                wr32(mem, actor + 0x15C, 9)
                wr64(mem, actor + 0x68, xf)
                wrf32(mem, xf + 0x280, depth)
                for f in range(1, 25):
                    lib.acnh_perf_on_frame_end(f, 700, 38_000_000)
                lib.acnh_perf_update_live_camera(
                    0, 0, 50, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, -50)
                # Age the nested path naturally, rather than invoking component gates
                # on frames whose actor never reached its component dispatch.
                for f in range(25, 40):
                    lib.acnh_perf_on_frame_end(f, 700, 38_000_000)
                    if not lib.acnh_perf_should_skip_actor_phase(ptr, actor, 2):
                        lib.acnh_perf_should_skip_component(ctypes.byref(c), comp, target, 2)
                actor_ticks = component_ticks = 0
                for f in range(40, 160):
                    lib.acnh_perf_on_frame_end(f, 700, 38_000_000)
                    if not lib.acnh_perf_should_skip_actor_phase(ptr, actor, 2):
                        actor_ticks += 1
                        if not lib.acnh_perf_should_skip_component(ctypes.byref(c), comp, target, 2):
                            component_ticks += 1
                assert actor_ticks == 120 // cadence
                assert component_ticks == actor_ticks, (
                    f"{label}, component residue {offset}: "
                    f"{component_ticks}/{actor_ticks} actor ticks reached component")
            print(f"PASS {label}: every component residue preserves all allowed actor ticks")


if __name__ == "__main__":
    run()
