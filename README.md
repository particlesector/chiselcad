# ChiselCAD

**A fast, precise, GPU-accelerated CSG modeler with OpenSCAD-compatible syntax.**

[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE)
[![Platform](https://img.shields.io/badge/platform-Windows%20%7C%20Linux-lightgrey)]()
[![C++20](https://img.shields.io/badge/C%2B%2B-20-informational)]()
[![Status](https://img.shields.io/badge/status-early%20development-orange)]()

---

## What is ChiselCAD?

ChiselCAD is an open-source 3D CAD modeler for engineers and makers who prefer
code-driven design. It reads OpenSCAD-syntax `.scad` files and renders them with
a modern Vulkan renderer — giving you a dramatically faster result than
legacy OpenGL-based tools.

It implements nearly all of the OpenSCAD language today — primitives, booleans,
transforms, control flow, user-defined functions/modules and function
literals, 2D extrusion, `color()`/`offset()`/`projection()`, and file I/O
(`include`/`use`/`import`/`surface`/`text`). See
[Supported Language](#supported-language) below for the full breakdown and
the repo's [open issues](https://github.com/particlesector/chiselcad/issues)
for the known gaps.

Correctness has been validated against real OpenSCAD both by source audit
and by diffing output against a live OpenSCAD binary on its own test corpus
(see `tests/tools/README.md`); every bug found that way is fixed and closed.
Remaining gaps are tracked as
[GitHub issues](https://github.com/particlesector/chiselcad/issues).

```scad
difference() {
    cube([50, 35, 7]);
    translate([25, 17.5, -1])
        cylinder(h = 9, r = 5.5);
    translate([6, 6, -1])
        cylinder(h = 9, r = 2.8);
}
```

> **ChiselCAD vs OpenSCAD at a glance**
>
> | | OpenSCAD | ChiselCAD |
> |---|---|---|
> | Renderer | Legacy OpenGL + OpenCSG | Vulkan, multi-light Blinn-Phong + rim lighting (PBR/SSAO planned) |
> | Boolean backend | CGAL (slow) / Manifold (experimental) | Manifold (always on) |
> | UI responsiveness | Blocks on F6 render | Async — UI never freezes |
> | Editor | Embedded QScintilla | External (VS Code) + file watch + diagnostics panel; embedded editor and LSP planned |
> | AI assistance | None | Claude integration (planned) |
> | Language coverage | Full OpenSCAD | Nearly all of the language; a handful of constructs remain (see below) |

---

## Features

- **Vulkan renderer** with multi-light Blinn-Phong shading, rim lighting, and ACES tonemapping (PBR + SSAO on the roadmap)
- **Async dual-phase preview** — instant primitive display while booleans evaluate in the background
- **[Manifold](https://github.com/elalish/manifold) boolean backend** — 100–1000× faster than CGAL
- **OpenSCAD-syntax compatible** — `.scad` files work as-is for most of the language (see below)
- **VS Code integration** — edit in VS Code, ChiselCAD hot-reloads on save with live error feedback
- **ImGui interface** — lightweight, dockable, fast
- **Cross-platform** — Windows and Linux (macOS planned)
- **C++20** throughout

### Supported Language

| Category | Supported |
|---|---|
| Primitives (3D) | `cube`, `sphere`, `cylinder`, `polyhedron()` |
| Primitives (2D) | `square`, `circle`, `polygon`, `text()` (`font=` takes a font file, or the name of a font from `use <font.ttf>`) |
| Booleans / CSG | `union()`, `group()`, `difference()`, `intersection()`, `hull()`, `minkowski()` |
| Transforms | `translate()`, `rotate()`, `scale()`, `mirror()`, `multmatrix()`, `color()`, `resize()` |
| CSG modifiers | `#` (highlight), `%` (background), `!` (root), `*` (disable) |
| Control flow | `for`, `if`/`else`, `let`, ternary `?:`, ranges (`[a:b]`/`[a:b:c]`), list comprehensions (multi-variable and C-style `for`, `if`/`else`, `let`, `each`, nested) |
| Operators | arithmetic incl. `^`, comparison, logical; vector scaling, dot, matrix products |
| Functions & modules | user-defined `function`/`module`, `children()`/`$children` (and the deprecated `child()`), named + default args |
| Built-ins | full math set, string/vector helpers (`concat`, `str`, `len`, `lookup`, `rands`, ...) |
| 2D → 3D | `linear_extrude`, `rotate_extrude` (including nested extrusion), `offset()`, `projection()` |
| File I/O | `include <>`, `use <>` (per-file diagnostics), `import()` (STL, OFF, 3MF, AMF, DXF, SVG), `dxf_dim()`, `dxf_cross()`, `surface()` (`.dat` or `.png`) |
| Diagnostics | `echo()`, `assert()` (as statements and as chained expressions) |
| Quality | `$fn`, `$fs`, `$fa`, `$vpr`/`$vpt`/`$vpd`/`$vpf` (global and per-node) |
| Export | Binary STL |

The OpenSCAD language and CSG engine are feature-complete and validated
against real OpenSCAD, both by source audit and by diffing output against a
live OpenSCAD binary on its own test corpus. What's left —
non-STL export, and a few other known gaps — is tracked as
[GitHub issues](https://github.com/particlesector/chiselcad/issues).

### Libraries

`include <>` and `use <>` look for a file next to the script first, and then in these
folders, so that scripts using MCAD and other OpenSCAD libraries find them:

1. the folders in the `OPENSCADPATH` environment variable
2. OpenSCAD's folder for your libraries: `Documents\OpenSCAD\libraries` on Windows,
   `~/.local/share/OpenSCAD/libraries` on Linux
3. ChiselCAD's own: `%APPDATA%\.chiselcad\libraries` or `~/.chiselcad/libraries`
4. the `libraries` folder of OpenSCAD, if it's installed in its usual place

---

## Download

Don't want to build from source? Grab a prebuilt binary from the
[Releases page](https://github.com/particlesector/chiselcad/releases/latest) —
Windows and Linux x64 archives are attached to every release. Unzip/untar and
run `chiselcad` (or `chiselcad_cli` for headless `.scad` → STL conversion).
ChiselCAD is still early/prerelease software — see [Project Status](#project-status)
below.

On Linux, **File → Open** and **File → Export STL** need `zenity` or `kdialog`. Most
desktops come with one of them.

## Building

### Prerequisites

- CMake 3.25+
- Vulkan SDK 1.3+
- vcpkg
- A C++20 compiler (MSVC 2022, GCC 12+, or Clang 15+)

### Windows / Linux

```bash
git clone https://github.com/particlesector/chiselcad.git
cd chiselcad
git submodule update --init --recursive

cmake -B build -DCMAKE_TOOLCHAIN_FILE=$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake
cmake --build build --config Release
```

The binary will be at `build/chiselcad` (Linux) or `build/Release/chiselcad.exe` (Windows).

### Dependencies

All resolved via vcpkg:

| Library | Purpose |
|---|---|
| Vulkan + VMA | GPU rendering |
| GLFW | Window + input |
| ImGui (docking) | UI |
| portable-file-dialogs | File dialogs (not on Windows) |
| Manifold | CSG boolean operations |
| Clipper2 | 2D boolean operations and strokes |
| GLM | Math |
| spdlog | Logging |
| nlohmann-json | Config |
| ImGuiColorTextEdit | Embedded code editor |

---

## VS Code Workflow

1. Open a `.scad` file in VS Code
2. Launch ChiselCAD and open it with **File → Open** (or pass the path as an argument)
3. ChiselCAD monitors the file, and those it includes, uses or imports — every save triggers an instant re-evaluation
4. Errors appear in ChiselCAD's diagnostics panel with file/line/column — click to jump

A full LSP extension for VS Code is planned (see [docs/roadmap.md](docs/roadmap.md)).

---

## Documentation

| Document | Description |
|---|---|
| [docs/architecture.md](docs/architecture.md) | Full system architecture, subsystem design, and key decisions |
| [docs/roadmap.md](docs/roadmap.md) | Planned features and future direction |
| [CONTRIBUTING.md](CONTRIBUTING.md) | How to contribute |

---

## Project Status

ChiselCAD is in **active development**. The core rendering pipeline, CSG
evaluator, and nearly all of the OpenSCAD language are implemented and
working (see [Supported Language](#supported-language) above). Current focus
is closing the remaining language gaps tracked in
[docs/roadmap.md](docs/roadmap.md) and the v4 tooling/visual-quality work,
before making a full drop-in-replacement claim.

If you want to follow along or contribute, see [CONTRIBUTING.md](CONTRIBUTING.md).

---

## License

MIT — see [LICENSE](LICENSE).

ChiselCAD uses [Manifold](https://github.com/elalish/manifold) (Apache 2.0),
[Dear ImGui](https://github.com/ocornut/imgui) (MIT), and other open-source
libraries. See [docs/architecture.md](docs/architecture.md) for the full dependency list.
