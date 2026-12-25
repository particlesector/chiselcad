#include "SourceLoader.h"

#include "Builtins.h"
#include "Lexer.h"
#include "Parser.h"
#include "util/PathSuffix.h"
#include "util/PathUtf8.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <system_error>
#include <utility>

namespace chisel::lang {

namespace {

// ---------------------------------------------------------------------------
// Loader — recursion state for one loadSource() call.
// ---------------------------------------------------------------------------
class Loader {
  public:
    explicit Loader(std::vector<std::filesystem::path> libraryDirs)
        : m_libraryDirs(std::move(libraryDirs)) {}

    DiagList diagnostics;
    std::vector<std::string> fileTable;           // SourceLoc::fileId -> path, in open order
    std::set<std::filesystem::path> dependencies; // see LoadedSource
    std::vector<FontFile> fontFiles;
    std::vector<std::unique_ptr<ParseResult>> libraries; // every used file, once

    // `isRoot` distinguishes "the file the caller asked to load" from a file
    // reached via include/use, both for the diagnostic wording and so the
    // root-missing diagnostic carries a non-empty filePath (see loadSource —
    // DiagnosticsPanel treats an empty filePath+loc as a silent runtime
    // warning, not a clickable error, which is wrong for "file not found").
    ParseResult loadFile(const std::filesystem::path& path, bool isRoot, SourceLoc refLoc = {},
                         const std::string& refFile = "") {
        dependencies.insert(path);
        std::error_code ec;
        std::filesystem::path canonical = std::filesystem::weakly_canonical(path, ec);
        std::filesystem::path key = ec ? path : canonical;

        for (const auto& active : m_activeStack) {
            if (active == key) {
                addError("circular include: " + chisel::util::pathToUtf8(path), refLoc, refFile);
                return {};
            }
        }

        std::ifstream f(path, std::ios::binary);
        // Linux opens a directory like a file, and only fails to read it.
        if (!f.is_open() || std::filesystem::is_directory(path, ec)) {
            addError((isRoot ? "cannot open file: " : "cannot open included file: ") +
                         chisel::util::pathToUtf8(path) + searchedDirs(path),
                     refLoc, refFile);
            return {};
        }
        std::string src((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        f.close();

        const std::string pathStr = chisel::util::pathToUtf8(path);
        const uint32_t fileId = static_cast<uint32_t>(fileTable.size());
        fileTable.push_back(pathStr);

        Lexer lexer(src, pathStr, fileId);
        auto tokens = lexer.tokenize();
        for (const auto& d : lexer.diagnostics())
            diagnostics.push_back(d);

        Parser parser(std::move(tokens), pathStr);
        ParseResult result = parser.parseUnresolved();
        for (const auto& d : parser.diagnostics())
            diagnostics.push_back(d);

        m_activeStack.push_back(std::move(key));
        resolveIncludes(result, path);
        m_activeStack.pop_back();

        return result;
    }

    // Tells builtin modules from user-defined ones, once everything that the
    // file includes or uses is there.
    void resolve(ParseResult& result) {
        for (auto& d : resolveBuiltins(result)) {
            d.filePath = fileTable[d.loc.fileId];
            diagnostics.push_back(std::move(d));
        }
    }

  private:
    std::vector<std::filesystem::path> m_libraryDirs;
    std::set<std::filesystem::path> m_notFound;       // what findFile() returned for lack of a file
    std::vector<std::filesystem::path> m_activeStack; // cycle detection
    std::map<std::filesystem::path, const ParseResult*> m_libraryAt;

    // The file that include<name> or use<name> in a file in `baseDir` refers to. If
    // there's none, the path in `baseDir`, for the error message.
    std::filesystem::path findFile(const std::filesystem::path& baseDir,
                                   const std::filesystem::path& name) {
        const auto isFile = [this](const std::filesystem::path& path) {
            dependencies.insert(path);
            std::error_code ec;
            return std::filesystem::exists(path, ec) && !std::filesystem::is_directory(path, ec);
        };
        const std::filesystem::path local = baseDir / name;
        if (name.has_root_path() || isFile(local))
            return local;
        for (const auto& dir : m_libraryDirs)
            if (isFile(dir / name))
                return dir / name;
        m_notFound.insert(local);
        return local;
    }

    // For the error message about a file that couldn't be opened: where else it was
    // looked for, if anywhere.
    std::string searchedDirs(const std::filesystem::path& path) const {
        std::string text;
        if (!m_notFound.contains(path))
            return text;
        for (const auto& dir : m_libraryDirs)
            text += (text.empty() ? " (library folders searched: " : ", ") +
                    chisel::util::pathToUtf8(dir);
        return text.empty() ? text : text + ")";
    }

    // The file at `path`, loaded as a library. Two files can use each other, so
    // it's registered before anything it uses is loaded.
    const ParseResult* loadLibrary(const std::filesystem::path& path, SourceLoc refLoc,
                                   const std::string& refFile) {
        std::error_code ec;
        const std::filesystem::path canonical = std::filesystem::weakly_canonical(path, ec);
        const auto [it, isNew] = m_libraryAt.try_emplace(ec ? path : canonical);
        if (!isNew)
            return it->second;

        libraries.push_back(std::make_unique<ParseResult>());
        ParseResult* library = libraries.back().get();
        it->second = library;
        // It isn't pasted into the files being loaded, so it may include them.
        const auto activeStack = std::exchange(m_activeStack, {});
        *library = loadFile(path, /*isRoot=*/false, refLoc, refFile);
        m_activeStack = activeStack;
        return library;
    }

    static void addUse(ParseResult& result, const ParseResult* library) {
        std::erase(result.uses, library); // the last `use` of a file counts
        result.uses.push_back(library);
    }

    // A font is never parsed. Any script can select one that any file uses. Like
    // in OpenSCAD, one that can't be opened doesn't keep the rest from rendering.
    void addFont(const std::filesystem::path& path, const IncludeStmt& stmt,
                 const std::string& filePath) {
        if (stmt.kind == IncludeStmt::Kind::Include)
            addError("a font can't be included; write use <" + stmt.path + ">", stmt.loc, filePath);
        else if (std::error_code ec; !std::filesystem::is_regular_file(path, ec))
            addDiag(DiagLevel::Warning,
                    "cannot open font: " + chisel::util::pathToUtf8(path) + searchedDirs(path),
                    stmt.loc, filePath);
        else
            fontFiles.push_back({path, stmt.loc});
    }

    void addError(std::string msg, SourceLoc loc, std::string filePath) {
        addDiag(DiagLevel::Error, std::move(msg), loc, std::move(filePath));
    }

    void addDiag(DiagLevel level, std::string msg, SourceLoc loc, std::string filePath) {
        Diagnostic d;
        d.level = level;
        d.message = std::move(msg);
        d.loc = loc;
        d.filePath = std::move(filePath);
        diagnostics.push_back(std::move(d));
    }

    // $fn/$fs/$fa: the including file's own *explicit* setting always wins
    // (globalFnSet/etc. — not just "differs from the language default", which
    // can't tell "explicitly set to the default value" apart from "never
    // set"). An included file's setting only applies where the includer left
    // it unset. Parser flattens statement order away within a file (see
    // AST.h), so this can't honor exact textual position beyond that.
    static void mergeGlobalQuality(ParseResult& into, const ParseResult& from) {
        if (!into.globalFnSet && from.globalFnSet) {
            into.globalFn = from.globalFn;
            into.globalFnSet = true;
        }
        if (!into.globalFsSet && from.globalFsSet) {
            into.globalFs = from.globalFs;
            into.globalFsSet = true;
        }
        if (!into.globalFaSet && from.globalFaSet) {
            into.globalFa = from.globalFa;
            into.globalFaSet = true;
        }
    }

    // Splices `child`'s vectors into `result`'s at index `pos` (clamped to
    // the vector's current size — earlier splices in the same file can only
    // have grown it), moving each element rather than copying.
    template <typename T>
    static void spliceAt(std::vector<T>& dst, std::vector<T>&& src, size_t pos) {
        pos = std::min(pos, dst.size());
        dst.insert(dst.begin() + static_cast<std::ptrdiff_t>(pos),
                   std::make_move_iterator(src.begin()), std::make_move_iterator(src.end()));
    }

    // Resolves every include<>/use<> directive recorded in `result` (which
    // was just parsed from `selfPath`), splicing each included file's content in at
    // the directive's recorded position rather than appending at the end, so
    // that e.g. a reassignment after the include still overrides a value the
    // included file set (textual-paste fidelity, within what the flattened
    // per-file vectors can represent — see mergeGlobalQuality above).
    void resolveIncludes(ParseResult& result, const std::filesystem::path& selfPath) {
        std::vector<IncludeStmt> includes = std::move(result.includes);
        result.includes.clear();

        const std::string selfPathStr = chisel::util::pathToUtf8(selfPath);
        const std::filesystem::path baseDir = selfPath.parent_path();

        // How many items earlier includes in this same file have already
        // inserted into each category vector — added to each subsequent
        // include's recorded (pre-splice) index so it lands in the right
        // place in the now-growing vector.
        size_t rootsOffset = 0, assignOffset = 0, moduleOffset = 0, functionOffset = 0;

        for (const auto& inc : includes) {
            const std::filesystem::path childPath =
                findFile(baseDir, chisel::util::utf8ToPath(inc.path));
            if (chisel::util::isFontFile(childPath)) {
                addFont(childPath, inc, selfPathStr);
                continue;
            }
            if (inc.kind == IncludeStmt::Kind::Use) {
                addUse(result, loadLibrary(childPath, inc.loc, selfPathStr));
                continue;
            }
            ParseResult child = loadFile(childPath, /*isRoot=*/false, inc.loc, selfPathStr);

            // Sizes must be captured before spliceAt moves out of `child` —
            // a moved-from vector's size is unspecified, not guaranteed 0.
            const size_t nModules = child.moduleDefs.size();
            const size_t nFunctions = child.functionDefs.size();
            const size_t nRoots = child.roots.size();
            const size_t nAssigns = child.assignments.size();

            spliceAt(result.moduleDefs, std::move(child.moduleDefs),
                     inc.moduleIndex + moduleOffset);
            spliceAt(result.functionDefs, std::move(child.functionDefs),
                     inc.functionIndex + functionOffset);
            spliceAt(result.roots, std::move(child.roots), inc.rootsIndex + rootsOffset);
            spliceAt(result.assignments, std::move(child.assignments),
                     inc.assignIndex + assignOffset);
            moduleOffset += nModules;
            functionOffset += nFunctions;
            rootsOffset += nRoots;
            assignOffset += nAssigns;

            for (const ParseResult* library : child.uses)
                addUse(result, library);
            mergeGlobalQuality(result, child);
        }
    }
};

} // namespace

LoadedSource loadSource(const std::filesystem::path& rootPath,
                        std::vector<std::filesystem::path> libraryDirs) {
    Loader loader(std::move(libraryDirs));
    LoadedSource out;
    out.result = loader.loadFile(rootPath, /*isRoot=*/true, {}, chisel::util::pathToUtf8(rootPath));
    for (const auto& library : loader.libraries)
        loader.resolve(*library);
    loader.resolve(out.result);
    out.result.libraries = std::move(loader.libraries);
    out.result.fontFiles = std::move(loader.fontFiles);
    out.diagnostics = std::move(loader.diagnostics);
    out.files = std::move(loader.fileTable);
    out.dependencies.assign(loader.dependencies.begin(), loader.dependencies.end());
    return out;
}

} // namespace chisel::lang
