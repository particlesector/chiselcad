# ChiselCAD — Architecture

**Stack:** C++20 · Vulkan · ImGui · CMake + vcpkg
**Platforms:** Windows, Linux (macOS later)
**Boolean Backend:** Manifold
**Async Strategy:** background worker thread runs Parse→Evaluate→Mesh→Convert
off the main/render thread; the UI never blocks on evaluation (see §7)

> **Note on this document:** this file previously drifted out of sync with
> the implementation (stale AST/CSG-tree examples, a cancellation model that
> was never actually built, dependencies and editor features that were never
> added). It was corrected against the current source in July 2026. If you
> find another mismatch, treat the code as ground truth and please fix this
> file to match it.

---

## 1. Design Goals

1. **Extreme performance** — boolean evaluation should never block the UI. Complex models that take minutes in OpenSCAD/CGAL should take seconds.
2. **Extreme precision** — double precision throughout the evaluation pipeline; float only at GPU upload.
3. **Visual quality** — Vulkan shading that looks like real objects, not 2010-era CAD wireframes. Currently multi-light Blinn-Phong (§10); a PBR material model and SSAO are roadmap items (v4), not yet implemented.
4. **Developer experience** — VS Code as the primary editor via file watch + jump-to-diagnostic today (§11); a real LSP extension and AI assistance panel are both planned (roadmap v4), not yet built.
5. **OpenSCAD compatibility** — `.scad` files targeting the supported language subset should produce identical geometry. An ongoing correctness audit (GitHub Issues) is closing gaps between that goal and the current implementation.

---

## 2. High-Level Pipeline

```
[Source File on disk]
        │ (file-watcher change event)
        ▼
[MeshBuilder::requestBuild — bumps generation counter]
        │
        ▼
[Lexer → Token Stream]
        │
        ▼
[Recursive Descent Parser]  ──► [Diagnostics]
        │
        ▼
[Interpreter + CSG Tree Evaluator (AST → CsgScene)]
        │
        ▼
[MeshEvaluator: CSG tree → Manifold booleans, per root]
        │             (superseded generations are discarded, not
        │              cooperatively cancelled mid-operation)
        ▼
[Vertex/Index Buffer Conversion (BuildPhase::Converting)]
        │
        ▼
[GPU Upload → Result Render]
        │
        └──► [STL Exporter]
```

This all runs on a single background `std::thread` owned by `MeshBuilder`
(see §7) — not a thread pool, and not `std::stop_token`-based cooperative
cancellation. There is currently no separate low-res preview-tessellation
phase distinct from the full evaluation; `BuildPhase` (Idle → Parsing →
Evaluating → Meshing → Converting → Done/Error) tracks progress through one
pipeline, and the main thread polls for a finished result each frame.

---

## 3. Repository Structure

```
chiselcad/
├── CMakeLists.txt
├── vcpkg.json
├── vcpkg-configuration.json
├── .clang-format
├── docs/
│   ├── architecture.md        ← this file
│   └── roadmap.md
├── resources/
│   └── fonts/                 # Bundled default font for text() (Roboto)
├── third_party/
│   └── stb/                   # Vendored stb_truetype.h + stb_image.h (public domain)
│
└── src/
    ├── main.cpp
    ├── app/
    │   ├── Application.h/cpp  # Main loop, init/shutdown, ImGui layout
    │   ├── AppState.h         # Global atomic state flags
    │   ├── Config.h/cpp       # User settings (JSON-backed)
    │   ├── FileDialog.h/cpp   # The system's Open and Save dialogs
    │   └── MeshBuilder.h/cpp  # Background parse→CSG→mesh pipeline (§7)
    ├── editor/
    │   ├── EditorPanel.h      # Reserved placeholder — embedded editor not
    │   │                      # yet implemented; see §11
    │   ├── FileWatcher.h/cpp + FileWatcherWin32.cpp/FileWatcherInotify.cpp
    │   ├── ExternalEditor.h/cpp # "Open in VS Code" + file sync
    │   └── DiagnosticsPanel.h/cpp
    ├── lang/
    │   ├── Token.h            # Token kinds + SourceLoc
    │   ├── Lexer.h/cpp
    │   ├── AST.h              # std::variant-based AST nodes (§5.2)
    │   ├── Expr.h              # Expression sub-variant (literals, ops, calls)
    │   ├── Value.h/cpp         # Runtime value type used by the interpreter (lists are shared)
    │   ├── Parser.h/cpp       # Recursive descent, error recovery
    │   ├── Builtins.h/cpp     # Tells builtin modules from user-defined ones (§5.2)
    │   ├── DegreeTrig.h       # sin(), cos(), ... in degrees, exact at special angles
    │   ├── Interpreter.h/cpp  # Expression evaluation, built-ins, variable env
    │   ├── SourceLoader.h/cpp # include/use resolution, circular-include detection
    │   └── Diagnostic.h
    ├── csg/
    │   ├── CsgNode.h          # CSG tree IR (separate from AST, §6)
    │   ├── Transforms.h/cpp   # Combines nodes, and rotates those together that turn the same way
    │   ├── CsgEvaluator.h/cpp # AST → CSG tree (modules, functions, children(), control flow)
    │   ├── PrimitiveGen.h/cpp # Primitive/extrusion tessellation
    │   ├── MeshEvaluator.h/cpp # CSG tree → Manifold → mesh
    │   ├── Alignment.h        # Makes coordinates the same that differ by a rounding error
    │   ├── Solids.h/cpp       # Boolean operations and hulls of solids, tolerant of rounding errors
    │   ├── Outlines.h/cpp      # Union and triangulation of large 2-D outlines
    │   ├── Minkowski2D.h/cpp  # minkowski() of 2-D shapes, with holes
    │   └── MeshCache.h/cpp    # LRU mesh cache, keyed by formatted params/transform
    ├── import/
    │   ├── StlLoader.h/cpp    # Render-independent binary/ASCII STL parsing
    │   ├── StlImporter.h/cpp  # render::Vertex wrapper around StlLoader
    │   ├── OffLoader.h/cpp    # import() OFF mesh parsing
    │   ├── DxfLoader.h/cpp    # import() DXF 2-D outlines: joins lines and arcs, inserts blocks; dxf_dim(), dxf_cross()
    │   ├── SvgLoader.h/cpp    # import() SVG shapes with transforms, units, styles and strokes
    │   ├── MiniXml.h/cpp      # Minimal flat XML tokenizer shared by 3MF/AMF/SVG
    │   ├── ZipReader.h/cpp    # Minimal ZIP (stored/deflate) entry extraction, for 3MF
    │   ├── ThreeMfLoader.h/cpp # import() 3MF mesh parsing (ZipReader + MiniXml)
    │   ├── AmfLoader.h/cpp    # import() AMF mesh parsing (MiniXml)
    │   ├── SurfaceLoader.h/cpp # surface() .dat/.png heightmap parsing
    │   ├── StbFontBackend.h/cpp # stb_truetype glyph outline/metric extraction
    │   ├── FontLibrary.h/cpp  # Finds text()'s font by name, among those the script `use`s
    │   ├── NaiveLtrShaper.h/cpp # Simple left-to-right text layout
    │   └── TextLoader.h/cpp   # Orchestrates the two into 2-D contours for text()
    ├── render/
    │   ├── VulkanContext.h/cpp
    │   ├── VmaAllocator.h/cpp
    │   ├── Swapchain.h/cpp
    │   ├── RenderGraph.h/cpp  # Currently a thin placeholder, not a full pass-graph
    │   ├── GpuMesh.h/cpp      # Vertex/index buffers (single pair, wait-idle on upload — §10)
    │   ├── Pipeline.h/cpp     # Solid / Wireframe / SolidEdges pipelines
    │   ├── Camera.h/cpp       # Arcball orbit
    │   ├── DepthRange.h       # Clipping planes that fit the size of the scene
    │   ├── Renderer.h/cpp
    │   └── shaders/
    │       ├── mesh.vert/frag       # Multi-light Blinn-Phong + rim + ACES tonemap
    │       ├── background.vert/frag # Procedural background (bgPipeline)
    │       ├── grid.vert/frag       # (compiled but currently unused — no grid pipeline exists)
    │       └── preview.vert/frag    # (compiled but currently unused by the app layer)
    ├── export/
    │   └── StlExporter.h/cpp
    └── util/
        ├── ThreadPool.h       # Unimplemented stub — not used by MeshBuilder
        ├── Debouncer.h        # Unimplemented stub — not used today
        ├── RingBuffer.h       # Lock-free SPSC — defined but currently unused (§7.3)
        ├── Stack.h, Stack{Win32,Posix}.cpp # How much stack is left, for recursion errors; running on a larger one
        ├── DeepDelete.h       # Deletes deeply nested trees without recursion
        ├── Numeric.h         # Converting any double to an integer, without undefined behaviour
        ├── PathUtf8.h         # UTF-8-correct string <-> std::filesystem::path
        ├── LibraryDirs.h/cpp  # The library folders that include/use search
        ├── PolygonMesh.h/cpp  # Splitting (concave) faces into triangles, turning inside-out meshes round
        ├── PathSuffix.h       # Case-insensitive filename-suffix matching (import()/surface() format dispatch)
        └── Log.h              # spdlog wrapper
```

---

## 4. Dependencies

Resolved via vcpkg (`vcpkg.json`):

```json
{
  "dependencies": [
    "vulkan-memory-allocator",
    "glfw3",
    "imgui[vulkan-binding,glfw-binding,docking-experimental]",
    "glm",
    "manifold",
    "spdlog",
    "nlohmann-json",
    "catch2",
    "zlib"
  ]
}
```

Vulkan itself is located via `find_package(Vulkan REQUIRED)` against the
system Vulkan SDK, not vcpkg. `zlib` (raw DEFLATE decompression, via
`find_package(ZLIB REQUIRED)`) backs `import()`'s `.3mf` support — 3MF is a
ZIP archive and `src/import/ZipReader.h/cpp` needs an inflate implementation,
not a dependency any other subsystem uses. Three more dependencies are
vendored directly in the source tree rather than pulled via vcpkg:
`third_party/stb/stb_truetype.h` (public domain, used by `text()`'s glyph
extraction), `third_party/stb/stb_image.h` (public domain, used by
`surface()`'s PNG heightmap decoding), and `resources/fonts/Roboto-Regular.ttf`
(Apache 2.0, the default font when `text()`'s `font=` is omitted).

**Embree is not currently a dependency.** It was previously planned as a
future BVH-accelerated spatial-query backend / custom-boolean research path
(see `docs/roadmap.md`, Future/Research), but nothing in the current pipeline
uses it — it isn't in `vcpkg.json` and there's no `find_package(embree3)` in
`CMakeLists.txt`.

---

## 5. Language Subsystem

### 5.1 Supported Syntax

- Primitives (3D): `cube`, `sphere`, `cylinder`, `polyhedron()`
- Primitives (2D): `square`, `circle`, `polygon`, `text()`
- Booleans/CSG: `union()`, `group()`, `difference()`, `intersection()`, `hull()`, `minkowski()`
- Transforms: `translate()`, `rotate()`, `scale()`, `mirror()`, `multmatrix()`, `color()`, `render()`, `resize()`
- CSG modifier characters: `#` (highlight), `%` (background), `*` (disable), `!` (root) — see §6
- Control flow: `for` (with ranges), `if`/`else`, statement- and expression-level `let`, ternary `?:`, list comprehensions (`[for (i=range) expr]`, also with several variables or C-style `[for (i=0; i<n; i=i+1) expr]`; `for`, `if`/`else`, `let` and `each` nest freely)
- Functions & modules: user-defined `function`/`module`, `children()`/`$children` (and the deprecated `child()`), named + default args, recursion
- Built-ins: full math set, string/vector helpers (`concat`, `str`, `chr`, `ord`, `len`, `lookup`, `rands`, `norm`, `cross`, ...)
- 2D → 3D: `linear_extrude`, `rotate_extrude` (including nested extrusion — extrude wrapping extrude), `offset()`, `projection()`
- File I/O: `include <>`, `use <>` (via `SourceLoader`, which also searches the library folders given by `util::libraryDirs()`; see §5.4 for the scope of a used file, with circular-include detection and per-file diagnostics for eval-time errors reached through either — `SourceLoc::fileId`, see §5.3/§5.4), `import()` (STL, OFF, 3MF, AMF as 3-D meshes; DXF, SVG as 2-D `Polygon2D` outlines — `layer=`, `origin=` and `scale=` for DXF, `center=` and `dpi=` for SVG, `$fn`/`$fa`/`$fs` for the curves of both), `surface()` (`.dat` text heightmaps or `.png` grayscale-luminance heightmaps)
- Diagnostics: `echo()`, `assert()` — as statements and as chained expressions (`assert(cond, msg) expr`)
- Quality: `$fn`, `$fs`, `$fa` — both global (file-scope) and per-node overrides
- Literals: numbers, strings, vectors `[x,y,z]`, `true`/`false`, `undef`
- Comments: `//` and `/* */`

### 5.2 AST Design

Uses `std::variant` over inheritance — no vtables, exhaustive matching with
`std::visit`, cache-friendly layout. The real variant (`src/lang/AST.h`) has
grown well beyond the original three node kinds as the language expanded:

```cpp
using AstNode = std::variant<
    PrimitiveNode, BooleanNode, TransformNode, IfNode, ForNode,
    ModuleCallNode, ExtrusionNode, LetNode, ColorNode, OffsetNode,
    ProjectionNode>;
using AstNodePtr = util::DeepPtr<AstNode>; // a unique_ptr that deletes deep trees without recursion
```

`ModuleCallNode` covers both built-in calls (echo/assert/children/etc.) and
user-defined module invocation. The `Parser` creates one for every
`name(...)` statement, since a user-defined module replaces a builtin of the
same name wherever it's visible, and its definition may come later or from
another file. Once a file and everything it includes or uses is parsed,
`resolveBuiltins()` (`src/lang/Builtins.h`) replaces the calls that do mean a
builtin with that builtin's own node type, or flags them `isBuiltin` if it
has none. A used library is resolved on its own, before its definitions are
added to the file using it, so that file's modules can't change what the
library's own `cube()` means.

Each primitive/extrusion node stores its arguments as
`std::unordered_map<std::string, ExprPtr>` — raw expression trees, not
resolved doubles — so a call like `cube(size = w * 2)` carries
`w * 2` unevaluated until the `Interpreter` resolves it against the current
variable environment. For example:

```cpp
struct PrimitiveNode {
    enum class Kind { Cube, Sphere, Cylinder, Square2D, Circle2D, Polygon2D };
    Kind kind;
    std::unordered_map<std::string, ExprPtr> params; // "r", "h", "$fn", etc.
    bool center = false;
    SourceLoc loc;
};
```

A parallel `Expr` variant (`src/lang/Expr.h`) covers the expression
sub-language: literals, binary/unary/ternary ops, indexing, function calls,
vector literals, and `let`/`assert`/`echo` expressions.

`assert()` and `echo()` exist both as statements (`ModuleCallNode`) and as
expressions (`AssertExpr`/`EchoExpr`). Both forms share one implementation in
`Interpreter` (`runAssert()`/`runEcho()`), which owns the ordered echo log and
the fatal-error state (`evalAbort()`). `CsgEvaluator` turns that state into a
`Diagnostic` and stops the script, and moves the log into
`CsgScene::echoMessages` when evaluation finishes.

### 5.3 Parser Error Strategy

- **Error recovery:** on syntax error, skip to next `}` or `;` and continue
- **Multiple errors:** all diagnostics collected; never hard-stop on first error
- **Source locations:** every node carries `SourceLoc` for diagnostic display and VS Code jump

### 5.4 Diagnostic

```cpp
enum class DiagLevel { Info, Warning, Error };

struct Diagnostic {
    DiagLevel level;
    std::string message;
    SourceLoc loc;
    std::string filePath;
};
```

**Per-file diagnostics across `include`/`use` (v3 Phase 4):** `SourceLoc`
(`src/lang/Token.h`) carries a `fileId` alongside `line`/`col`/`offset` — the
`Lexer` stamps its constructor-supplied `fileId` onto every token it emits,
and the `Parser` copies `token.loc` verbatim into every AST/`Expr` node it
builds, so `fileId` propagates through parsing for free. `SourceLoader`
(`loadSource()`) assigns each file a `fileId` in open order (root file is
always 0, matching `SourceLoc`'s own "0 is a sensible default" convention)
and returns the `fileId -> path` table as `LoadedSource::files`.

This matters because `include`/`use` don't concatenate source text — each
file is lexed/parsed independently and `SourceLoader` splices already-parsed
AST *nodes* from included files into the including file's `ParseResult` — so once
`Lexer`/`Parser` are done, `filePath` string on lex/parse-time diagnostics
is all a *file's own* diagnostics need, but **eval-time** diagnostics
(`assert()`, `import()`/`surface()`/`text()`/`polyhedron()` errors, module
recursion limit — all produced later, by `CsgEvaluator` walking the already-
merged tree) have no such string to copy from; they only have the AST node's
`SourceLoc`. `MeshBuilder` threads `LoadedSource::files` into
`CsgEvaluator::fileTable` before evaluation, and `CsgEvaluator` resolves
`loc.fileId -> filePath` itself at each diagnostic-construction site
(`resolveFilePath()`), so these diagnostics carry the correct file even when
the failing `assert()`/`import()`/etc. call is reached through `include`/
`use`. The same `fileTable` also fixes `import()`/`surface()`/`text()`'s
relative-path resolution: a relative path resolves against the directory of
the file that actually contains the call (via `resolveFilePath(call.loc.fileId)`),
not always the root file's directory (`CsgEvaluator::baseDir`, which is now
only the fallback when `fileTable` is unset or the id is out of range).

**The scope of a used file:** `use` doesn't splice anything. Each used file is
loaded once and keeps its own `ParseResult`, which the files using it point to
(`ParseResult::uses`); the root owns them all, since two files may use each
other. A function or module that isn't found at file scope is looked up in the
used files, last one first, but not in those that they use themselves. Calling
one enters a file scope of the library's own (`Interpreter::CallScope`), where
only the library's variables and definitions are visible.

OpenSCAD runs a used file's assignments again for each call into it.
`Interpreter::startLibrary()` does the same only if that could make a
difference: if they print something, use unseeded `rands()` or
`parent_module()`, or read a `$` variable of the caller. Otherwise the first
call's scope is reused, so that a library with large tables stays fast.

---

## 6. CSG Tree (Intermediate Representation)

The AST is not used directly for rendering or evaluation. `CsgEvaluator` walks
the AST (using the `Interpreter` to resolve every `ExprPtr` param to a
concrete value) and builds a separate **CSG Tree** (`src/csg/CsgNode.h`). This
decouples the language from the geometry engine and enables subtree caching.

**Key design decision:** the matrix of a `translate()`, `rotate()`, ... is
stored in the node of what it applies to, not in a node of its own. Several
children are combined into one node first, so the matrix applies to the
**result**. `rotate(...) difference() { a(); b(); }` cuts `b` off before anything
is rotated. If the parts were rotated first, faces that were in the same plane
would differ by a rounding error, and paper-thin layers would remain between
them. For the same reason, matrices and coordinates are in double precision.

The tree has six kinds of nodes:

```cpp
using CsgNode    = std::variant<CsgLeaf, CsgBoolean, CsgExtrusion, CsgOffset, CsgProjection, CsgResize>;
using CsgNodePtr = std::shared_ptr<CsgNode>;

struct CsgLeaf {
    enum class Kind { Cube, Sphere, Cylinder, Square2D, Circle2D, Polygon2D, Mesh, Polyhedron };
    Kind kind = Kind::Cube;
    std::unordered_map<std::string, double> params; // resolved, not ExprPtr
    bool center = false;
    glm::dmat4 transform{1.0};
    ColorAttr color;
    // Polygon2D: resolved contour points/paths.
    // Mesh (import()/surface()) and Polyhedron (polyhedron()): raw
    // triangle-soup positions/indices.
};

struct CsgBoolean {
    enum class Op { Union, Difference, Intersection, Hull, Minkowski };
    Op op = Op::Union;
    std::vector<CsgNodePtr> children;
    glm::dmat4 transform{1.0}; // of the result
    ColorAttr color;
    int levels = 0; // how many CsgBooleans are nested in it
};
```

`CsgExtrusion` (`linear_extrude`/`rotate_extrude`), `CsgOffset` (`offset()`),
`CsgProjection` (`projection()`), and `CsgResize` (`resize()`) follow the
same shape: resolved params (or, for `CsgResize`, resolved `newX/newY/newZ`
and `autoX/autoY/autoZ` fields), a `children` list, a `transform` of the
result, and a `ColorAttr`. `CsgResize` doesn't become a matrix in the
AST→CSG walk: unlike `scale()`, its scale factor
depends on the tessellated bounding box of its children, which doesn't exist
until `MeshEvaluator` builds an actual `manifold::Manifold` — so
`CsgEvaluator` only resolves `newsize`/`auto` into the node, and
`MeshEvaluator::evalResize()` unions the children, measures
`Manifold::BoundingBox()`, and computes+applies the scale from that.

**Parts that are rotated the same way** (`src/csg/Transforms.h`) are combined
before they are rotated, even if each has its own `rotate()`. `combineNodes()`
takes the rotation out of the children that share one, puts them into a node of
their own, and rotates that. Their distances are rounded to 10 decimals, which
removes the rounding errors of the matrices. `MeshEvaluator::model()` does the
same for the objects of the file.

**`ColorAttr`** is a `{ bool has; glm::vec4 value; }` pair that accumulates
top-down — a nested `color()` overrides its
ancestor's for its own subtree. It's a per-*node* attribute, not per-*leaf*:
because Manifold booleans merge a subtree's children into one mesh with no
surviving per-part identity, `color()` tints a whole boolean result rather
than individual children the way OpenSCAD's CGAL-based per-facet coloring
can.

**CSG modifier characters (`# % ! *`)** are parsed as a `Modifier` bitmask
(`src/lang/AST.h`) stamped onto whichever `AstNode` they prefix — any
statement, at file scope or nested in a block — and interpreted centrally in
`CsgEvaluator::evalNode()`:
- `*` (disable) — the subtree isn't evaluated at all; `evalNode()` returns
  `nullptr` for it immediately, so nested `echo()`/`assert()`/module calls
  never run.
- `#` (highlight) — the node's own `ColorAttr` is forced to a fixed tint,
  exactly like an implicit `color()` wrapper, while it still participates in
  its parent's boolean normally. Like nested `color()`, the tint is only
  visible once the node is (or is inside) a `CsgScene` root, per the
  boolean-merge limitation below.
- `%` (background) — excluded from its parent's boolean (doesn't affect the
  computed result) and instead pushed onto a new `CsgScene::backgroundRoots`
  list, meshed and rendered like any other root but kept out of
  `MeshBuilder`'s volume/surface-area/triangle-count stats and out of the
  STL-exportable index range (`BuildResult::realIndexCount`).
- `!` (root) — every `!`-tagged node encountered anywhere in the tree is
  collected; if that list is non-empty once the whole tree has been walked,
  `CsgEvaluator::evaluate()` replaces `CsgScene::roots` with exactly that
  list (discarding `backgroundRoots` too), matching OpenSCAD's "only show
  this" semantics.

Both `#` and `%` render as fully opaque tints rather than OpenSCAD's
translucent preview — there is no alpha-blending pipeline yet (`render::Vertex`
has no alpha channel, and no pipeline enables `blendEnable`; see §10 and the
v4 roadmap).

**Caching:** unlike the earlier design sketch, no hash is stored on the CSG
node itself. `MeshCache` (see §9) builds a cache key on demand by formatting
each node's resolved params and transform into a string
(`src/csg/MeshEvaluator.cpp`'s key-building helpers) rather than a
precomputed bottom-up hash.

**Scopes:** `Scope` (`src/lang/Scope.h`) holds the variables and definitions
of a file, block or call, and links to the scope it's written in. Names are
looked up along those links, so a function or module sees what surrounds its
definition, never its caller's variables. `Interpreter::enterScope()` returns a
guard that ends the scope again, and `CallScope` is one for calls. Within a block,
`CsgEvaluator::enterBlock()` runs all of its assignments before any other
statement, using the same rule as file scope (`Interpreter::runAssignments()`):
a repeated name keeps its first position but takes its last value. The
assignments in a block passed to a user module run once per call, before the
module's body, and aren't counted as children.

`$` variables are dynamically scoped: a callee, and a module's `children()`,
see those set by whoever is currently calling them. The `Interpreter` keeps one
set of current values and a log of changes, which the scope guard undoes.

A function literal shares its scope instead of copying it, so it sees variables
assigned after it. When it's also stored in that scope, the two form a
`shared_ptr` cycle. `CapturedScopes` breaks simple cycles as soon as the scope
ends, and any others when the `Interpreter` is destroyed.

**Recursion** is only limited by the stack. `Parser`, `Interpreter` and
`CsgEvaluator` ask `util::stackLeft()` at every level and stop with an error
when little is left, because the stack that a level takes depends on the code
around the call. `runBuild()` runs on a thread with a stack of 256 MiB, enough
for tens of thousands of calls. The lists and strings of a script may take 2 GiB
in total (`Value::bytesInUse()`), which stops a recursion that never ends and
appends to a list.

**Arguments that can't be used**, like the text in `translate([1, "a", 2])`,
are ignored as a whole, with a warning. `undef` counts as not given and is
ignored without one. See `CsgEvaluator::numberArg()` and `vectorArg()`.

**2D shapes at the top level** are shown as thin plates, but aren't part of the
model: `runBuild()` moves them to `CsgScene::backgroundRoots`, with the objects
marked `%`. There's a warning for them, and for 2D shapes among 3D ones, which
are left out.

Known differences from OpenSCAD 2021.01:

- A parameter's default value can see the other parameters.
- Function literals made in a list comprehension keep their own iteration's
  variable instead of sharing the last one.
- `surface(invert = true)` turns the heights upside down but keeps the solid
  where it is, with its lowest point near z = 0. In OpenSCAD the heights become
  negative: an image gives a solid from about z = -100 to 0.
- `polygon(points, [0, 1, 2])` is a polygon with one path. OpenSCAD wants
  `[[0, 1, 2]]` and gives no geometry.
- `translate([1, "a", 2])` doesn't move anything, and other transforms with a
  number that can't be used have no effect either. OpenSCAD does the same for
  `translate()`, but `rotate()`, `scale()` and `mirror()` still use some of the others.
- 2D shapes are left out where they are combined with 3D ones. In OpenSCAD the
  first one decides which kind is left out.
- Curves in SVG and DXF files have at least 64 segments per turn unless `$fn` is set.
- `import()` of an SVG file reads `<use>`, nested `<svg>`s and the rules of a `<style>`
  element, leaves out hidden elements and clipping paths, and gives a line the ends that
  its style asks for. Shapes that overlap are added together. An open path with a fill
  is closed and filled.
- `import()` of a DXF file reads the arcs of polylines (bulges), the base point of a
  block and arrays of blocks, and it ignores an outline that is there twice. What it can't
  read, e.g. a `SPLINE`, is listed in a warning.
- `linear_extrude(file = "a.dxf")` and `rotate_extrude(file = "a.dxf")` also read SVG
  files. The `scale` of a `linear_extrude()` is only that of the top; OpenSCAD scales the
  drawing with it as well.
- `dxf_dim()` can read the angles of three points, and its arguments don't need names.
  `dxf_cross()` finds the first pair of lines that really cross, wherever they are in the
  file.
- `linear_extrude()` with both a twist and different scales for x and y has enough slices
  for both. In OpenSCAD only the twist counts.
- Extrusions have at most two million triangles or so. Beyond that, the number of slices
  or segments is reduced, with a warning.

---

## 7. Async Evaluation Pipeline

This is implemented by `MeshBuilder` (`src/app/MeshBuilder.h/cpp`), which is
simpler than earlier design sketches for this document described — there is
one background worker thread, not a thread pool, and cancellation is a
generation counter, not `std::stop_token`.

### 7.1 State Machine

`BuildPhase` (`MeshBuilder.h`):

```
Idle → Parsing → Evaluating → Meshing → Converting → Done
                                                     ↘ Error
```

`Evaluating` covers Lexer/Parser/Interpreter/`CsgEvaluator` (AST → `CsgScene`);
`Meshing` covers `MeshEvaluator` (`CsgScene` → `manifold::Manifold` per root,
i.e. where the actual boolean ops happen); `Converting` builds vertex/index
buffers from the resulting meshes.

### 7.2 Cancellation

There is no cooperative mid-operation cancellation (no `std::stop_token`,
`std::jthread`, or thread pool — `src/util/ThreadPool.h` exists only as an
unimplemented stub). Instead, `MeshBuilder::requestBuild()` increments an
atomic generation counter (`m_currentGen`). `buildOne()` re-checks
`gen == m_currentGen` at a handful of checkpoints between pipeline phases and
bails out early if a newer build has been requested; `poll()` additionally
discards any finished `BuildResult` whose generation doesn't match the
current one. A build that's already deep inside a single Manifold operation
runs that operation to completion — cancellation only takes effect at the
checkpoints between phases, not instantaneously.

> **Known gap:** the final stats-writing block in `buildOne()` (elapsed time,
> volume, surface area, triangle/vertex counts, `BuildPhase::Done`) is not
> gated by a generation check the way the actual mesh result is, so the
> on-screen stats overlay can transiently show a superseded generation's
> numbers even though the rendered geometry itself stays correct. Tracked in
> GitHub Issues.

### 7.3 Thread Model

```
Main Thread:      ImGui + Vulkan render loop, calls requestBuild()/poll() each frame
Worker Thread:     single std::thread owned by MeshBuilder, runs the full
                    Parsing→Evaluating→Meshing→Converting pipeline serially
```

Handoff is a mutex-protected `std::unique_ptr<BuildResult>` (not a lock-free
ring buffer — `src/util/RingBuffer.h` exists but isn't currently used
anywhere in the codebase). The worker signals via a condition variable when
new work arrives; `poll()` takes the result mutex briefly each frame to check
for a finished, non-stale build.

---

## 8. Primitive Tessellation

```cpp
struct TessParams {
    int    fn  = 0;     // $fn: fixed segment count (0 = auto)
    double fs  = 2.0;   // $fs: max segment size in mm
    double fa  = 12.0;  // $fa: max angle per segment in degrees
    bool   preview = false;
};
```

> **Design note — `$fn`/`$fs`/`$fa` scoping:** In OpenSCAD these are *special variables*
> that cascade lexically through the tree (a child can override them for its subtree,
> e.g. `sphere($fn = 64)`). `CsgEvaluator::storeResolution()` resolves the values in
> effect for every round leaf, extrusion and offset — the node's own argument, else
> the current environment, which holds anything set by an enclosing block, module
> or call — and stores them in the node's `params`. `PrimitiveGen` and
> `MeshEvaluator` read them from there.

- **Cube:** 12 triangles (2 per face)
- **Sphere:** UV sphere, segment count resolved from `TessParams`
- **Cylinder:** Triangle fan caps, resolved segment count for radial edges
- All geometry computed in `glm::dvec3` (double), cast to `glm::vec3` on GPU upload

---

## 9. Boolean Evaluation (Manifold)

`MeshEvaluator` (`src/csg/MeshEvaluator.h/cpp`) walks the `CsgScene` produced
by `CsgEvaluator` and converts it to Manifold meshes:

```cpp
class MeshEvaluator {
public:
    explicit MeshEvaluator(MeshCache& cache);
    bool useManifoldSphere = false; // Manifold's built-in sphere vs. the
                                     // OpenSCAD-compatible UV sphere
    std::vector<manifold::Manifold> evaluate(const CsgScene& scene);

private:
    manifold::Manifold    evalNode(const CsgNode&, const PrimitiveGen&);
    manifold::Manifold    evalLeaf(const CsgLeaf&, const PrimitiveGen&);
    manifold::Manifold    evalBoolean(const CsgBoolean&, const PrimitiveGen&);
    manifold::Manifold    evalExtrusion(const CsgExtrusion&, const PrimitiveGen&);
    manifold::Manifold    evalResize(const CsgResize&, const PrimitiveGen&);
    manifold::CrossSection getChildCrossSection(const CsgNode&, const PrimitiveGen&);
};
```

`getChildCrossSection()` is also where nested extrusion (`linear_extrude()`/
`rotate_extrude()` wrapping another extrude) is resolved: the inner
`CsgExtrusion` is fully evaluated to its 3-D `manifold::Manifold` first (its
own transform already applied by `evalExtrusion()`), then flattened to a
silhouette via `Manifold::Project()` — the same technique `CsgProjection`
uses for `projection()` — so the outer extrude re-extrudes a well-defined
2-D cross-section instead of the geometry being dropped.

A `union()` isn't evaluated on its own if it's inside another one or a
`difference()`: `addParts()` only collects the solids, which are then united all
at once. A `difference()` only cuts the ones whose bounding boxes its other
children touch. Otherwise a module that calls itself, with one more part each
time, would be slow, because the whole model is calculated again at every level.

That needs the parts in their final place, so transforms get in the way of it. They
are only applied to the result, as described in §6, in nodes that have less than 100
levels of others inside. Further out, they're applied to every part, and thin layers
can remain between those.

`Solids.h/cpp` has the boolean operations. Coordinates of the operands that differ
by less than about 1e-9 mm are made the same first (`align()`), so it doesn't matter
how a part got to its place: faces at 10/3 and at 1/3 + 3 still cancel out.
Coordinates that only differ within one solid are left alone, because `Warp()`
calculates all normals again, which can go wrong for slivers. For faces in exactly
the same plane, Manifold decides by the normals of the vertices which one is in
front. That's wrong at some corners, and leaves a face without thickness. Rounding
every solid on its own wouldn't do, as two values that are almost the same can be
rounded differently. `hullOf()` leaves out points that are almost the same as
another one, as Manifold's hull can be dented otherwise. It also checks that no
point is outside of the result, and tries again with the points turned if one is.

Before a combination is moved, only the parts that touch each other are united
(`uniteTouching()`). Copies in a ring that are a quarter turn apart are rotated together,
for example. As one solid, they'd overlap with all the others' bounding boxes, and
uniting such solids is very slow.

Coordinates are in double precision until a mesh is shown or exported. A solid that
doesn't fit into single precision is an error then (`checkRange()`).

`Outlines.h/cpp` has the 2-D operations. Clipper rounds coordinates to 8 decimals,
which would be enough for 2-D shapes not to line up with solids. So it gets them
scaled up (`clipperScale()`), and coordinates are aligned as for solids. The rest of
the file deals with 2-D outlines of thousands of points. Clipper is slow
if many edges are at the same y, so shapes are turned by 90 degrees if that helps.
`triangulate()` replaces Manifold's triangulation from `kLargeOutline` points on.
Its result is checked, and Manifold's own function takes over if it's no good. An
outline of more than `kMaxOutlinePoints` isn't extruded, as that would need too
much memory. `offsetRound()` is `offset(r = ...)`, with as many points at a corner as
in OpenSCAD, which Manifold's doesn't have. An `offset(r = ...)` of another one
leaves out points that make a difference of less than 0.00001 mm, or their number
would double every time.

Each **root** node is evaluated independently and returned as a separate
`manifold::Manifold` (so objects nested inside other objects stay visible,
matching OpenSCAD's preview) — the caller concatenates vertex buffers
across roots. OpenSCAD also puts an implicit `union()` around the file, so if
the bounding boxes of any two roots overlap or touch, `runBuild()` merges all of
them as well. That mesh (`BuildResult::mergedVerts`) isn't shown, but it's what
the STL export and the volume/area/triangle statistics use. Note there is no `std::stop_token` parameter here: this
function runs to completion once called; cancellation of a stale build
happens one level up, at `MeshBuilder`'s phase checkpoints (§7.2), not by
interrupting an in-progress Manifold operation.

`MeshCache` (§6) stores completed geometry keyed by a string built from each
node's resolved params and transform, with LRU eviction and a configurable
entry-count budget (default 128). As noted in §6, this cache is currently
instantiated fresh inside every `MeshBuilder::buildOne()` call rather than
persisted across rebuilds, so in practice it only helps with duplicate leaves
*within* a single evaluation pass, not across file saves — a known gap
tracked in GitHub Issues.

---

## 10. Vulkan Renderer

### Render Passes

Verified against the current `Pipeline`/`Renderer` code:

1. Background pass — full-screen triangle, procedural background (`bgPipeline`, `background.vert/frag`)
2. Mesh pass — `solidPipeline` or `wirePipeline` depending on `RenderMode` (`Solid`/`Wireframe`/`SolidEdges`, drawing the same mesh with different `VkPolygonMode`/depth settings for the edges overlay)
3. ImGui

`RenderGraph.h/cpp` currently exists as a thin placeholder rather than a full
pass-ordering/barrier abstraction — pass sequencing lives directly in
`Renderer.cpp` today. Shading is **multi-light Blinn-Phong** (three
directional lights + a camera-relative rim light + ACES filmic tonemapping,
see `mesh.frag`), not PBR — a PBR material model and SSAO are both roadmap
items (v4), not yet implemented. There is no separate depth pre-pass.

### Camera

Arcball orbit (`src/render/Camera.h/cpp`).

### GPU Mesh Upload

`GpuMesh` (`src/render/GpuMesh.h/cpp`) holds a single vertex/index buffer
pair, not a double-buffered pair with an atomic read index. `Renderer`
calls `vkDeviceWaitIdle()` before destroying and recreating the buffers on
each upload — safe, but not lock-free; there is currently no
render-thread-never-stalls guarantee during a mesh swap.

### When a Frame Is Drawn

The present mode is FIFO, so nothing is drawn more often than the screen shows it. The
main loop draws for a moment after any input, during a build, and in presentation mode.
Otherwise it sleeps in `glfwWaitEventsTimeout()` and only wakes up ten times per second to
look at the watched files and an open file dialog. Whatever else changes the picture has to
call `Application::redraw()`.

---

## 11. Editor System

ChiselCAD currently has one editing mode: **external**. A `FileWatcher`
(`src/editor/FileWatcher.h`, with `FileWatcherWin32.cpp`/`FileWatcherInotify.cpp`
backends) monitors a `.scad` file on disk and every other file its last build read or
looked for (`BuildResult::files`: included and used scripts, imported files, fonts); on
modification, the file is re-read and fed into `MeshBuilder`'s pipeline. Diagnostics appear in
`DiagnosticsPanel`; clicking one fires `code --goto filepath:line:col` to
jump to the location in VS Code (`ExternalEditor.h/cpp`). Without VS Code, it's opened in
a text editor, but never with whatever program its type belongs to: a script can include
any file, also one that would be run.

An **embedded** editor mode (an in-app ImGui text panel with syntax
highlighting and inline error squiggles) is planned but not built —
`src/editor/EditorPanel.h` is currently a three-line reserved placeholder
with no corresponding `.cpp`, and is not compiled into the project (absent
from `CMakeLists.txt`'s source list). Don't rely on architecture text
elsewhere implying it exists today.

---

## 12. Export — Binary STL

```
Header:           80 bytes
Triangle count:   uint32_t
Per triangle:     normal (vec3) + v0/v1/v2 (vec3 each) + attribute (uint16_t = 0)
```

Pulled from the latest evaluated `manifold::Manifold`. Triggered via
`File → Export STL`.

---

## 13. Key Design Decisions

| Decision | Choice | Rationale |
|---|---|---|
| Boolean backend | Manifold | Apache 2.0, parallel, robust, 100–1000× faster than CGAL |
| AST design | `std::variant` | No vtables, exhaustive matching, cache-friendly |
| Transforms | In the node of what they apply to, after the children are combined | Rounding errors can't separate faces that are in the same plane (§6) |
| Cancellation | Generation counter (not `std::stop_token`) | Simpler than cooperative cancellation; coarser-grained — see §7.2 |
| Mesh precision | double in eval, float on GPU | Max precision through pipeline, GPU perf on upload |
| Mesh handoff | Mutex-protected result pointer (not lock-free) | Simpler than a ring buffer; contention is negligible at one build per file save |
| File watch | Platform-native | inotify / FindFirstChangeNotification on the folders |
| Error recovery | Skip-to-delimiter | Maximizes useful output while user is mid-edit |
| Shading | Multi-light Blinn-Phong + rim + ACES tonemap | Simpler and cheaper than PBR for v1-v2.5; PBR/SSAO are roadmap items (v4) |

Spatial-query acceleration (previously listed here as an Embree-backed
future direction) has been moved to `docs/roadmap.md`'s Future/Research
section — it isn't a current dependency (see §4).
