#!/usr/bin/env python3
"""Regenerates src/window_icon_data.hpp from assets/window-icon.rgba.

The asset is the same 64x64 RGBA blob embedded in the Windows executable
resource (src/app.rc); POSIX builds include the generated header instead so
glfwSetWindowIcon has pixel data without shipping loose files.
"""
from pathlib import Path

root = Path(__file__).resolve().parent.parent
data = (root / "assets" / "window-icon.rgba").read_bytes()
size = 64
assert len(data) == size * size * 4, f"expected {size * size * 4} bytes, got {len(data)}"

out = [
    "// Generated from assets/window-icon.rgba by cmake/gen_window_icon.py.",
    "// Do not edit by hand; re-run the script after changing the asset.",
    "#pragma once",
    "#include <cstddef>",
    "#include <cstdint>",
    "namespace mrc {",
    f"constexpr std::size_t window_icon_size = {size};",
    "constexpr std::uint8_t window_icon_rgba[] = {",
]
for start in range(0, len(data), 16):
    out.append("    " + ",".join(str(b) for b in data[start:start + 16]) + ",")
out += ["};", "}", ""]
(root / "src" / "window_icon_data.hpp").write_text("\n".join(out))
print(f"wrote src/window_icon_data.hpp ({size}x{size} RGBA)")
