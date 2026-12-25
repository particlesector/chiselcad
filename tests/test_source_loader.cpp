#include "lang/AST.h"
#include "lang/Interpreter.h"
#include "lang/SourceLoader.h"
#include "util/LibraryDirs.h"

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <stdexcept>

using namespace chisel::lang;

#ifndef CHISELCAD_TEST_FIXTURE_DIR
#  error "CHISELCAD_TEST_FIXTURE_DIR must be defined by the build (see CMakeLists.txt)"
#endif

static std::filesystem::path fixture(const std::string& relPath) {
    return std::filesystem::path(CHISELCAD_TEST_FIXTURE_DIR) / relPath;
}

static bool hasError(const DiagList& diags) {
    for (const auto& d : diags)
        if (d.level == DiagLevel::Error) return true;
    return false;
}

// ---------------------------------------------------------------------------
// include<> — splices roots/assignments/moduleDefs/functionDefs
// ---------------------------------------------------------------------------
TEST_CASE("SourceLoader:include splices roots, assignments, and moduleDefs", "[source-loader][tier-e]") {
    auto loaded = loadSource(fixture("include_basic/main.scad"));
    REQUIRE_FALSE(hasError(loaded.diagnostics));

    REQUIRE(loaded.result.assignments.size() == 1);
    REQUIRE(loaded.result.assignments[0].name == "size");

    REQUIRE(loaded.result.moduleDefs.size() == 1);
    REQUIRE(loaded.result.moduleDefs[0].name == "box");

    // box(); and translate(...) cube(1); from main.scad itself
    REQUIRE(loaded.result.roots.size() == 2);

    // No unresolved include directives should remain after loading.
    REQUIRE(loaded.result.includes.empty());
}

// ---------------------------------------------------------------------------
// use<> — the file stays separate
// ---------------------------------------------------------------------------
TEST_CASE("SourceLoader:a used file is kept separate from the file using it",
          "[source-loader][tier-e]") {
    auto loaded = loadSource(fixture("use_basic/main.scad"));
    REQUIRE_FALSE(hasError(loaded.diagnostics));

    REQUIRE(loaded.result.uses.size() == 1);
    const ParseResult& library = *loaded.result.uses[0];
    REQUIRE(library.moduleDefs.size() == 1);
    CHECK(library.moduleDefs[0].name == "thing");
    CHECK(library.assignments.size() == 1);

    // lib.scad's own `leftover_size = 1;` and `cube(leftover_size);` must
    // NOT leak into the using file.
    REQUIRE(loaded.result.assignments.empty());
    REQUIRE(loaded.result.moduleDefs.empty());
    REQUIRE(loaded.result.roots.size() == 1); // just main.scad's `thing();`
}

TEST_CASE("SourceLoader:files can use each other", "[source-loader][issue147]") {
    auto loaded = loadSource(fixture("use_scope/cycle_a.scad"));
    REQUIRE(loaded.diagnostics.empty());
    // The root is loaded once more, as a library.
    REQUIRE(loaded.result.libraries.size() == 2);
    REQUIRE(loaded.result.uses.size() == 1);
    const ParseResult* b = loaded.result.uses[0];
    REQUIRE(b->uses.size() == 1);
    CHECK(b->uses[0] != &loaded.result);
    CHECK(b->uses[0]->uses == std::vector{b});
}

// ---------------------------------------------------------------------------
// include<> splices at the directive's textual position, not at the end —
// a reassignment after the include must still see the included value.
// ---------------------------------------------------------------------------
TEST_CASE("SourceLoader:include splices assignments at the directive's position, not the end", "[source-loader][tier-e]") {
    // main.scad: x = 1; include <order_lib.scad>  (order_lib.scad: x = 2;)
    //            y = x;
    // Textual paste would read as: x=1; x=2; y=x; -> x ends at 2, y sees 2.
    // Appending the include at the end of the vector instead would give
    // x=1; y=x; x=2; -> y would see x's *old* value (1), which is wrong.
    auto loaded = loadSource(fixture("order/main.scad"));
    REQUIRE_FALSE(hasError(loaded.diagnostics));
    REQUIRE(loaded.result.assignments.size() == 3);

    Interpreter interp;
    interp.loadAssignments(loaded.result);
    REQUIRE(interp.getVar("x").asNumber() == 2.0);
    REQUIRE(interp.getVar("y").asNumber() == 2.0);
}

// ---------------------------------------------------------------------------
// Circular include — must terminate and report an error, not hang/crash
// ---------------------------------------------------------------------------
TEST_CASE("SourceLoader:circular include is reported and does not hang", "[source-loader][tier-e]") {
    auto loaded = loadSource(fixture("cycle/a.scad"));
    REQUIRE(hasError(loaded.diagnostics));

    bool sawCircular = false;
    for (const auto& d : loaded.diagnostics)
        if (d.message.find("circular include") != std::string::npos) sawCircular = true;
    REQUIRE(sawCircular);
}

// ---------------------------------------------------------------------------
// Diamond include — same file reached via two different branches is not a
// cycle (no "currently being loaded" file is revisited).
// ---------------------------------------------------------------------------
TEST_CASE("SourceLoader:diamond include is not treated as a cycle", "[source-loader][tier-e]") {
    auto loaded = loadSource(fixture("diamond/main.scad"));
    REQUIRE_FALSE(hasError(loaded.diagnostics));

    // common.scad's module is merged once per include site (no dedup), so it
    // appears twice — that's expected, not a bug (see SourceLoader.h).
    int sharedCount = 0;
    for (const auto& m : loaded.result.moduleDefs)
        if (m.name == "shared") ++sharedCount;
    REQUIRE(sharedCount == 2);

    REQUIRE(loaded.result.roots.size() == 1); // main.scad's `shared();`
}

// ---------------------------------------------------------------------------
// Missing file — reported with the referencing file's path, not silently
// dropped.
// ---------------------------------------------------------------------------
TEST_CASE("SourceLoader:missing included file is reported with a diagnostic", "[source-loader][tier-e]") {
    auto loaded = loadSource(fixture("missing/main.scad"));
    REQUIRE(hasError(loaded.diagnostics));

    bool sawMissing = false;
    for (const auto& d : loaded.diagnostics) {
        if (d.message.find("cannot open included file") != std::string::npos) {
            sawMissing = true;
            REQUIRE(d.filePath == fixture("missing/main.scad").string());
        }
    }
    REQUIRE(sawMissing);
}

TEST_CASE("SourceLoader:including a directory is reported", "[source-loader]") {
    auto loaded = loadSource(fixture("missing/directory.scad"));
    REQUIRE(loaded.diagnostics.size() == 2);
    for (const auto& d : loaded.diagnostics)
        CHECK(d.message.find("cannot open included file") != std::string::npos);
}

// ---------------------------------------------------------------------------
// Missing root file — reported, not thrown/crashed.
// ---------------------------------------------------------------------------
TEST_CASE("SourceLoader:missing root file is reported, not thrown", "[source-loader][tier-e]") {
    auto loaded = loadSource(fixture("does_not_exist/main.scad"));
    REQUIRE(hasError(loaded.diagnostics));
    REQUIRE(loaded.result.roots.empty());
}

// ---------------------------------------------------------------------------
// Modules with a builtin's name (issue #144)
// ---------------------------------------------------------------------------
TEST_CASE("SourceLoader:redefined builtins across include and use", "[source-loader][issue144]") {
    // The statement calls a user-defined module, rather than a builtin.
    auto isUserCall = [](const AstNodePtr& stmt) {
        const auto* call = std::get_if<ModuleCallNode>(stmt.get());
        return call && !call->isBuiltin;
    };
    auto body = [](const LoadedSource& loaded,
                   const std::string& module) -> const std::vector<AstNodePtr>& {
        std::vector<const ParseResult*> files{&loaded.result};
        for (const auto& library : loaded.result.libraries)
            files.push_back(library.get());
        for (const ParseResult* file : files)
            for (const auto& def : file->moduleDefs)
                if (def.name == module)
                    return def.body;
        FAIL("no module " << module);
        throw std::logic_error("unreachable");
    };

    // A used library's definition also applies to the file using it, but not
    // the other way round.
    auto used = loadSource(fixture("builtin_override/use.scad"));
    REQUIRE_FALSE(hasError(used.diagnostics));
    CHECK(isUserCall(used.result.roots.at(0)));
    CHECK(isUserCall(body(used, "lib_cube").at(0)));
    CHECK_FALSE(isUserCall(body(used, "plain").at(0)));
    CHECK_FALSE(isUserCall(body(used, "plain").at(1)));

    // use isn't transitive.
    auto nested = loadSource(fixture("builtin_override/use_nested.scad"));
    REQUIRE_FALSE(hasError(nested.diagnostics));
    CHECK_FALSE(isUserCall(nested.result.roots.at(0)));
    CHECK(isUserCall(body(nested, "nested").at(0)));

    // An included file is part of the one including it.
    auto included = loadSource(fixture("builtin_override/include.scad"));
    REQUIRE_FALSE(hasError(included.diagnostics));
    CHECK(isUserCall(body(included, "plain").at(0)));
    CHECK_FALSE(isUserCall(body(included, "plain").at(1)));
}

// ---------------------------------------------------------------------------
// Library folders
// ---------------------------------------------------------------------------
TEST_CASE("SourceLoader:files that aren't next to the script are found in the library folders",
          "[source-loader][library-dirs]") {
    const std::vector<std::filesystem::path> dirs = {fixture("library_dirs/missing"),
                                                     fixture("library_dirs/first"),
                                                     fixture("library_dirs/second")};
    const auto loaded = loadSource(fixture("library_dirs/project/main.scad"), dirs);
    REQUIRE_FALSE(hasError(loaded.diagnostics));

    std::vector<std::filesystem::path> files(loaded.files.begin(), loaded.files.end());
    for (auto& file : files)
        file = file.lexically_relative(fixture("library_dirs"));
    // The first folder wins, but a file next to the script comes before all of them.
    CHECK(files == std::vector<std::filesystem::path>{
                       "project/main.scad", "first/Lib/boxes.scad", "first/Lib/helper.scad",
                       "second/Lib/sizes.scad", "project/local.scad"});
}

TEST_CASE("SourceLoader:the error for a missing library lists the folders searched",
          "[source-loader][library-dirs]") {
    const auto loaded =
        loadSource(fixture("library_dirs/project/main.scad"), {fixture("library_dirs/missing")});
    REQUIRE(hasError(loaded.diagnostics));
    CHECK(loaded.diagnostics[0].message.find("library folders searched: ") != std::string::npos);
    CHECK(loaded.diagnostics[0].message.find("missing") != std::string::npos);

    // They aren't searched for an absolute path.
    const auto absolute = loadSource(fixture("library_dirs/project/absolute.scad"),
                                     {fixture("library_dirs/missing")});
    REQUIRE(hasError(absolute.diagnostics));
    CHECK(absolute.diagnostics[0].message.find("searched") == std::string::npos);
}

TEST_CASE("LibraryDirs:a search path is split at its separators", "[library-dirs]") {
    using chisel::util::splitSearchPath;
    using Paths = std::vector<std::filesystem::path>;
#ifdef _WIN32
    CHECK(splitSearchPath(L"C:\\a;;C:\\b c;") == Paths{"C:\\a", "C:\\b c"});
    CHECK(splitSearchPath(L"").empty());
#else
    CHECK(splitSearchPath("/a::/b c:") == Paths{"/a", "/b c"});
    CHECK(splitSearchPath("").empty());
#endif
}
