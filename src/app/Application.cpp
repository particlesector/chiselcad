#include "Application.h"
#include <GLFW/glfw3.h>
#include <imgui_impl_glfw.h>
#include <imgui_impl_vulkan.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <spdlog/spdlog.h>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>

#include "editor/ExternalEditor.h"
#include "util/PathUtf8.h"
#include "util/ResourcePaths.h"

namespace chisel::app {
using namespace chisel::io;

// Font scale lookup (indexed by m_config.fontSize: 0=small, 1=normal, 2=large)
static constexpr std::array<float, 3> kFontScales = { 0.85f, 1.0f, 1.3f };

// Formats an integer with comma thousands separators, e.g. 47024 → "47,024"
static std::string formatCount(uint32_t n) {
    std::string s = std::to_string(n);
    int i = static_cast<int>(s.size()) - 3;
    while (i > 0) { s.insert(static_cast<size_t>(i), ","); i -= 3; }
    return s;
}

// ---------------------------------------------------------------------------
// ctor / dtor
// ---------------------------------------------------------------------------
Application::Application(std::filesystem::path scadPath) {
    // Absolute, because it's also saved for the next start, which may be in another
    // folder.
    if (!scadPath.empty())
        m_state.scadPath = std::filesystem::absolute(scadPath);
    m_config = Config::load(Config::defaultPath());
    m_fontScale = kFontScales[std::clamp(m_config.fontSize, 0, 2)];
}

Application::~Application() {
    // This also runs if the initialisation failed halfway. Each destroy() skips what
    // isn't there, but all except the last one need a device.
    if (m_ctx.device()) {
        vkDeviceWaitIdle(m_ctx.device());
        shutdownImGui();
        m_renderer.destroy(m_ctx.device(), m_vma.handle());
        m_pipeline.destroy(m_ctx.device());
        m_swapchain.destroy(m_ctx.device());
        m_vma.destroy();
    }
    m_ctx.destroy();
    if (m_window)
        glfwDestroyWindow(m_window);
    glfwTerminate();
}

// ---------------------------------------------------------------------------
// run
// ---------------------------------------------------------------------------
void Application::run() {
    initWindow();
    initVulkan();
    initImGui();

    m_camera.init(m_config.cameraDistance);
    m_camera.setState(m_config.cameraYaw, m_config.cameraPitch,
                      m_config.cameraDistance,
                      {m_config.cameraTargetX, m_config.cameraTargetY, m_config.cameraTargetZ});
    m_meshBuilder.setWarnOverlappingRoots(m_config.warnOverlappingRoots);

    // Restore last-opened file when none was provided on the command line
    if (!m_state.scadPath.empty()) {
        openPath(std::exchange(m_state.scadPath, {}));
    } else if (!m_config.lastFilePath.empty()) {
        const std::filesystem::path lastPath = util::utf8ToPath(m_config.lastFilePath);
        std::error_code ec;
        if (std::filesystem::exists(lastPath, ec))
            openPath(lastPath, /*keepView=*/true); // the restored one
    }

    m_lastFrameTime = glfwGetTime();

    while (!glfwWindowShouldClose(m_window) && m_state.running) {
        // Drawing is limited by the refresh rate. While there's nothing to draw, this sleeps
        // until there's input, or it's time to look at the files and the dialogs again.
        const bool isBuilding = m_meshBuilder.isBusy(); // before poll() below
        if (m_minimised || !needsFrame())
            glfwWaitEventsTimeout(isBuilding && !m_minimised ? 1.0 / 30.0 : 0.1);
        else
            glfwPollEvents();
        if (m_watcher) m_watcher->poll();

        if (std::exchange(m_openRequested, false))
            openFile();
        if (std::exchange(m_reloadRequested, false))
            reload();
        if (const auto choice = m_fileDialog.poll(); choice && !choice->path.empty()) {
            if (choice->isSave)
                writeStl(choice->path);
            else
                openPath(choice->path);
            redraw();
        }

        double now = glfwGetTime();
        // Not more than this after a pause
        const float dt = std::min(static_cast<float>(now - m_lastFrameTime), 0.1f);
        m_lastFrameTime = now;

        if (m_presentationMode)
            m_camera.orbitYaw(dt * 0.5f); // ~28.6 deg/s

        if (m_state.meshDirty.exchange(false) && !m_isStlFile)
            reload();

        // The build of a script can end after an STL file was opened instead.
        if (auto result = m_meshBuilder.poll(); result && !m_isStlFile) {
            redraw();
            if (m_watcher)
                m_watcher->setFiles(result->files, result->startTime);
            if (m_watcher && !m_watcher->isWatching()) {
                lang::Diagnostic d;
                d.level = lang::DiagLevel::Warning;
                d.message = "Can't detect changes to all files of this model; use File > Reload";
                result->diags.push_back(std::move(d));
            }
            m_diagPanel.setDiagnostics(result->diags);
            if (!result->verts.empty()) {
                setMeshBounds(result->verts);
                if (m_firstMesh) {
                    fitToView();
                    m_firstMesh = false;
                }
                m_meshVerts      = result->verts;
                m_meshIndices    = result->indices;
                m_realIndexCount = result->realIndexCount;
                m_mergedVerts = std::move(result->mergedVerts);
                m_mergedIndices = std::move(result->mergedIndices);
                m_renderer.uploadMesh(m_ctx, m_vma, result->verts, result->indices);
            } else if (result->ok()) {
                // After an error, the last good model stays. This one is just empty.
                clearMesh();
            }
        }

        int w = 0, h = 0;
        glfwGetFramebufferSize(m_window, &w, &h);
        m_minimised = w == 0 || h == 0;
        if (m_minimised || !(needsFrame() || isBuilding))
            continue;

        if (m_resized) {
            m_swapchain.recreate(m_ctx, static_cast<uint32_t>(w), static_cast<uint32_t>(h));
            m_resized = false;
        }

        ImGui_ImplVulkan_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();
        ImGui::GetIO().FontGlobalScale = m_fontScale;
        drawImGui();
        ImGui::Render();

        bool ok = m_renderer.drawFrame(
            m_ctx, m_swapchain, m_pipeline, m_camera,
            static_cast<uint32_t>(w), static_cast<uint32_t>(h),
            m_renderMode);

        if (!ok)
            m_swapchain.recreate(m_ctx, static_cast<uint32_t>(w), static_cast<uint32_t>(h));
    }

    vkDeviceWaitIdle(m_ctx.device());

    // Persist window state
    int ww = 0, wh = 0;
    glfwGetWindowSize(m_window, &ww, &wh);
    if (ww > 0 && wh > 0) {
        m_config.windowWidth  = ww;
        m_config.windowHeight = wh;
    }

    // Persist camera state
    m_config.cameraDistance = m_camera.distance();
    m_config.cameraYaw      = m_camera.yaw();
    m_config.cameraPitch    = m_camera.pitch();
    m_config.cameraTargetX  = m_camera.target().x;
    m_config.cameraTargetY  = m_camera.target().y;
    m_config.cameraTargetZ  = m_camera.target().z;

    // Persist last opened file
    m_config.lastFilePath = util::pathToUtf8(m_state.scadPath);

    m_config.save(Config::defaultPath());
}

// ---------------------------------------------------------------------------
// Init helpers
// ---------------------------------------------------------------------------
void Application::initWindow() {
    const auto check = [](bool ok, const char* what) {
        if (ok)
            return;
        const char* reason = nullptr;
        glfwGetError(&reason);
        throw std::runtime_error(std::string(what) + ": " + (reason ? reason : "unknown error"));
    };
    check(glfwInit() == GLFW_TRUE, "Can't open a window");
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    m_window = glfwCreateWindow(m_config.windowWidth, m_config.windowHeight,
                                "ChiselCAD", nullptr, nullptr);
    check(m_window != nullptr, "Can't open a window");
    glfwSetWindowUserPointer(m_window, this);
    glfwSetScrollCallback(m_window, onScroll);
    glfwSetMouseButtonCallback(m_window, onMouseButton);
    glfwSetCursorPosCallback(m_window, onMouseMove);
    glfwSetKeyCallback(m_window, onKey);
    glfwSetFramebufferSizeCallback(m_window, onFramebufferResize);
    // The other events that change the picture, or that ImGui wants to know of. It calls
    // the callbacks that are set before its own.
    glfwSetWindowRefreshCallback(m_window, [](GLFWwindow* w) { onOther(w); });
    glfwSetWindowFocusCallback(m_window, [](GLFWwindow* w, int) { onOther(w); });
    glfwSetCursorEnterCallback(m_window, [](GLFWwindow* w, int) { onOther(w); });
    glfwSetCharCallback(m_window, [](GLFWwindow* w, unsigned int) { onOther(w); });
}

void Application::initVulkan() {
    m_ctx.init(m_window);

    int w = 0, h = 0;
    glfwGetFramebufferSize(m_window, &w, &h);
    m_vma.init(m_ctx.instance(), m_ctx.physDevice(), m_ctx.device());
    m_swapchain.init(m_ctx, static_cast<uint32_t>(w), static_cast<uint32_t>(h));
    m_pipeline.init(m_ctx.device(), m_swapchain.renderPass(),
                    chisel::util::resolveShaderDir(),
                    m_ctx.fillModeNonSolidSupported());
    m_renderer.init(m_ctx, m_swapchain);
}

void Application::initImGui() {
    std::array<VkDescriptorPoolSize, 1> poolSizes{{
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 16}
    }};
    VkDescriptorPoolCreateInfo pci{};
    pci.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    pci.flags         = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    pci.maxSets       = 16;
    pci.poolSizeCount = static_cast<uint32_t>(poolSizes.size());
    pci.pPoolSizes    = poolSizes.data();
    vkCreateDescriptorPool(m_ctx.device(), &pci, nullptr, &m_imguiPool);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    ImGui::StyleColorsDark();

    ImGui_ImplGlfw_InitForVulkan(m_window, true);

    ImGui_ImplVulkan_InitInfo ii{};
    ii.Instance       = m_ctx.instance();
    ii.PhysicalDevice = m_ctx.physDevice();
    ii.Device         = m_ctx.device();
    ii.QueueFamily    = m_ctx.graphicsFamily();
    ii.Queue          = m_ctx.graphicsQueue();
    ii.DescriptorPool = m_imguiPool;
    ii.MinImageCount  = 2;
    ii.ImageCount     = m_swapchain.imageCount();
    ii.ApiVersion                   = VK_API_VERSION_1_3;
    ii.PipelineInfoMain.RenderPass  = m_swapchain.renderPass();
    ii.PipelineInfoMain.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
    ImGui_ImplVulkan_Init(&ii);
}

void Application::shutdownImGui() {
    if (ImGui::GetCurrentContext()) {
        if (ImGui::GetIO().BackendRendererUserData)
            ImGui_ImplVulkan_Shutdown();
        if (ImGui::GetIO().BackendPlatformUserData)
            ImGui_ImplGlfw_Shutdown();
        ImGui::DestroyContext();
    }
    if (m_imguiPool) {
        vkDestroyDescriptorPool(m_ctx.device(), m_imguiPool, nullptr);
        m_imguiPool = VK_NULL_HANDLE;
    }
}

// ---------------------------------------------------------------------------
// File change
// ---------------------------------------------------------------------------
void Application::openScript(const std::filesystem::path& path) {
    m_diagPanel.setScadPath(path);
    m_watcher =
        std::make_unique<editor::FileWatcher>(path, [this] { m_state.meshDirty = true; });
    if (!m_watcher->isWatching())
        spdlog::warn("Can't detect changes to {}", util::pathToUtf8(path));
    m_meshBuilder.requestBuild(path, currentViewport());
}

void Application::setMeshBounds(const std::vector<render::Vertex>& verts) {
    glm::vec3 bmin{1e30f, 1e30f, 1e30f};
    glm::vec3 bmax{-1e30f, -1e30f, -1e30f};
    for (const auto& v : verts) {
        bmin = glm::min(bmin, v.pos);
        bmax = glm::max(bmax, v.pos);
    }
    m_meshBoundsMin = bmin;
    m_meshBoundsMax = bmax;
    m_hasMeshBounds = true;
    m_camera.setSceneBounds(bmin, bmax);
}

void Application::clearMesh() {
    m_meshVerts.clear();
    m_meshIndices.clear();
    m_realIndexCount = 0;
    m_mergedVerts.clear();
    m_mergedIndices.clear();
    m_hasMeshBounds = false;
    m_renderer.uploadMesh(m_ctx, m_vma, m_meshVerts, m_meshIndices);
}

// ---------------------------------------------------------------------------
// Camera helpers
// ---------------------------------------------------------------------------
void Application::fitToView() {
    if (!m_hasMeshBounds) return;
    m_camera.fitToBounds(m_meshBoundsMin, m_meshBoundsMax);
}

ViewportState Application::currentViewport() const {
    ViewportState vp;
    vp.vpr[0] = glm::degrees(m_camera.pitch());
    vp.vpr[1] = 0.0; // no roll in this camera model
    vp.vpr[2] = glm::degrees(m_camera.yaw());
    glm::vec3 t = m_camera.target();
    vp.vpt[0] = t.x;
    vp.vpt[1] = t.y;
    vp.vpt[2] = t.z;
    vp.vpd    = m_camera.distance();
    vp.vpf    = m_camera.fovDeg;
    return vp;
}

bool Application::needsFrame() const {
    // ImGui scrolls while a mouse button is held down, even if the mouse doesn't move.
    return m_presentationMode || m_resized || glfwGetTime() < m_drawUntil ||
           ImGui::IsAnyMouseDown();
}

void Application::redraw() {
    // Longer than for one frame, because ImGui needs a few to react to some events.
    m_drawUntil = glfwGetTime() + 0.3;
}

void Application::openFile() {
    if (m_fileDialog.isOpen()) return;
    m_error = m_fileDialog.open(m_state.scadPath.parent_path());
    redraw();
}

void Application::reload() {
    if (m_state.scadPath.empty()) return;
    if (m_isStlFile)
        loadStlFile(m_state.scadPath, /*keepView=*/true);
    else
        m_meshBuilder.requestBuild(m_state.scadPath, currentViewport());
}

void Application::openPath(const std::filesystem::path& path, bool keepView) {
    auto ext = util::pathToUtf8(path.extension());
    // lowercase the extension for comparison
    for (auto& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

    if (ext == ".stl") {
        loadStlFile(path, keepView);
        return;
    }

    // .scad path
    m_isStlFile      = false;
    m_state.scadPath = path;
    m_firstMesh      = !keepView;
    openScript(path);
}

void Application::loadStlFile(const std::filesystem::path& path, bool keepView) {
    auto mesh = io::loadStl(path);
    if (!mesh.error.empty()) {
        m_error = "STL load failed: " + mesh.error;
        spdlog::error("STL load failed: {}", mesh.error);
        return;
    }

    m_isStlFile      = true;
    m_stlTriCount    = static_cast<uint32_t>(mesh.indices.size() / 3);
    m_stlVertCount   = static_cast<uint32_t>(mesh.verts.size());
    m_state.scadPath = path; // used for window title / export default name
    m_firstMesh      = true;
    m_watcher.reset(); // no file watching for STL

    m_meshVerts      = mesh.verts;
    m_meshIndices    = mesh.indices;
    m_realIndexCount = static_cast<uint32_t>(mesh.indices.size());
    m_mergedVerts.clear();
    m_mergedIndices.clear();

    setMeshBounds(mesh.verts);
    if (!keepView)
        fitToView();
    m_firstMesh = false;

    m_renderer.uploadMesh(m_ctx, m_vma, mesh.verts, mesh.indices);
    spdlog::info("Loaded STL: {} ({} triangles)", util::pathToUtf8(path), m_stlTriCount);
}

void Application::exportStl() {
    if (m_meshVerts.empty() || m_fileDialog.isOpen()) return;
    if (m_realIndexCount == 0) {
        m_error = app::kNothingToExport;
        return;
    }
    std::filesystem::path defaultName = m_state.scadPath.stem();
    if (defaultName.empty()) defaultName = "export";
    defaultName += ".stl";

    m_error = m_fileDialog.save(m_state.scadPath.parent_path() / defaultName);
    redraw();
}

void Application::writeStl(std::filesystem::path outPath) {
    if (!outPath.has_extension()) {
        // The dialog asked whether to replace a file, but it didn't know of this one.
        outPath += ".stl";
        std::error_code ec;
        if (std::filesystem::exists(outPath, ec)) {
            m_error = util::pathToUtf8(outPath) +
                      " already exists. To replace it, enter its name with the extension.";
            return;
        }
    }

    // What's on the screen now: the model may have changed while the dialog was open.
    auto err = app::exportStl(outPath, m_meshVerts, m_meshIndices, m_realIndexCount, m_mergedVerts,
                              m_mergedIndices);
    if (!err.empty()) {
        m_error = err;
        spdlog::error("STL export failed: {}", err);
    } else {
        spdlog::info("Exported STL: {}", util::pathToUtf8(outPath));
    }
}

// ---------------------------------------------------------------------------
// Menu bar
// ---------------------------------------------------------------------------
void Application::drawMenuBar() {
    if (!ImGui::BeginMenuBar()) return;

    // --- File ---
    if (ImGui::BeginMenu("File")) {
        if (ImGui::MenuItem("Open...", "Ctrl+O"))
            openFile();
        ImGui::Separator();
        if (ImGui::MenuItem("Reload", "R", false, !m_state.scadPath.empty()))
            reload();
        ImGui::Separator();
        bool hasMesh = !m_meshVerts.empty();
        if (!hasMesh) ImGui::BeginDisabled();
        if (ImGui::MenuItem("Export STL..."))
            exportStl();
        if (!hasMesh) ImGui::EndDisabled();
        ImGui::Separator();
        if (ImGui::MenuItem("Exit"))
            m_state.running = false;
        ImGui::EndMenu();
    }

    // --- View ---

    if (ImGui::BeginMenu("View")) {
        ImGui::MenuItem("ChiselCAD Panel", nullptr, &m_showChiselPanel);
        if (ImGui::MenuItem("Presentation Mode", "P", m_presentationMode))
            m_presentationMode = !m_presentationMode;
        ImGui::Separator();
        if (ImGui::MenuItem("Preferences..."))
            m_showPrefs = true;
        ImGui::Separator();

        if (ImGui::BeginMenu("Rendering")) {
            bool isSolid     = (m_renderMode == render::RenderMode::Solid);
            bool isWire      = (m_renderMode == render::RenderMode::Wireframe);
            bool isSolidEdge = (m_renderMode == render::RenderMode::SolidEdges);
            if (ImGui::MenuItem("Solid",        nullptr, isSolid))     m_renderMode = render::RenderMode::Solid;
            if (ImGui::MenuItem("Wireframe",    nullptr, isWire))      m_renderMode = render::RenderMode::Wireframe;
            if (ImGui::MenuItem("Solid + Edges",nullptr, isSolidEdge)) m_renderMode = render::RenderMode::SolidEdges;
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Font Size")) {
            if (ImGui::MenuItem("Small",  nullptr, m_config.fontSize == 0)) { m_config.fontSize = 0; m_fontScale = kFontScales[0]; }
            if (ImGui::MenuItem("Normal", nullptr, m_config.fontSize == 1)) { m_config.fontSize = 1; m_fontScale = kFontScales[1]; }
            if (ImGui::MenuItem("Large",  nullptr, m_config.fontSize == 2)) { m_config.fontSize = 2; m_fontScale = kFontScales[2]; }
            ImGui::EndMenu();
        }
        ImGui::EndMenu();
    }

    // --- Camera ---
    if (ImGui::BeginMenu("Camera")) {
        if (ImGui::MenuItem("Fit All",    "F")) fitToView();
        ImGui::Separator();
        if (ImGui::MenuItem("Front",      "1")) m_camera.setNamedView(render::Camera::NamedView::Front);
        if (ImGui::MenuItem("Back",       "2")) m_camera.setNamedView(render::Camera::NamedView::Back);
        if (ImGui::MenuItem("Right",      "3")) m_camera.setNamedView(render::Camera::NamedView::Right);
        if (ImGui::MenuItem("Left",       "4")) m_camera.setNamedView(render::Camera::NamedView::Left);
        if (ImGui::MenuItem("Top",        "5")) m_camera.setNamedView(render::Camera::NamedView::Top);
        if (ImGui::MenuItem("Bottom",     "6")) m_camera.setNamedView(render::Camera::NamedView::Bottom);
        if (ImGui::MenuItem("Isometric",  "7")) m_camera.setNamedView(render::Camera::NamedView::Isometric);
        ImGui::EndMenu();
    }

    // --- Help ---
    if (ImGui::BeginMenu("Help")) {
        if (ImGui::MenuItem("About ChiselCAD"))
            m_showAbout = true;
        ImGui::EndMenu();
    }

    ImGui::EndMenuBar();
}

// ---------------------------------------------------------------------------
// Preferences popup
// ---------------------------------------------------------------------------
void Application::drawPrefsPopup() {
    if (m_showPrefs) {
        ImGui::OpenPopup("Preferences");
        m_showPrefs = false;
    }

    ImGui::SetNextWindowSize({360, 0}, ImGuiCond_Always);
    if (ImGui::BeginPopupModal("Preferences", nullptr,
                               ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove)) {

        // ── Analysis ─────────────────────────────────────────────────────
        ImGui::SeparatorText("Analysis");

        bool prev = m_config.warnOverlappingRoots;
        ImGui::Checkbox("Warn on overlapping root objects", &m_config.warnOverlappingRoots);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(
                "After each build, test whether any top-level objects\n"
                "overlap and warn if so. Has a small per-pair cost;\n"
                "disable for large scenes with many root objects.");
        if (m_config.warnOverlappingRoots != prev) {
            m_meshBuilder.setWarnOverlappingRoots(m_config.warnOverlappingRoots);
            if (!m_isStlFile)
                reload();
        }

        ImGui::Spacing();
        ImGui::Separator();
        if (ImGui::Button("Close", {80, 0}))
            ImGui::CloseCurrentPopup();

        ImGui::EndPopup();
    }
}

// ---------------------------------------------------------------------------
// ImGui
// ---------------------------------------------------------------------------
void Application::drawImGui() {
    // ------------------------------------------------------------------
    // Fullscreen host window — covers the full viewport.
    // The menu bar lives INSIDE this window (ImGuiWindowFlags_MenuBar) so
    // the dockspace starts immediately below it with no manual offset needed.
    // ------------------------------------------------------------------
    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::SetNextWindowViewport(vp->ID);

    constexpr ImGuiWindowFlags kHostFlags =
        ImGuiWindowFlags_MenuBar |
        ImGuiWindowFlags_NoTitleBar        | ImGuiWindowFlags_NoCollapse   |
        ImGuiWindowFlags_NoResize          | ImGuiWindowFlags_NoMove       |
        ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus |
        ImGuiWindowFlags_NoBackground;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding,  0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,   ImVec2(0, 0));
    ImGui::Begin("##DockHost", nullptr, kHostFlags);
    ImGui::PopStyleVar(3);

    drawMenuBar(); // renders into the window's menu bar slot via BeginMenuBar/EndMenuBar

    ImGuiID dockId = ImGui::GetID("MainDockSpace");
    bool needsLayout = (ImGui::DockBuilderGetNode(dockId) == nullptr);
    ImGui::DockSpace(dockId, ImVec2(0, 0), ImGuiDockNodeFlags_PassthruCentralNode);

    if (needsLayout) {
        ImGuiID left = 0, centre = 0;
        ImGui::DockBuilderSplitNode(dockId, ImGuiDir_Left, 0.25f, &left, &centre);
        ImGui::DockBuilderDockWindow("ChiselCAD", left);
        ImGui::DockBuilderFinish(dockId);
    }

    ImGui::End(); // ##DockHost

    // ------------------------------------------------------------------
    // ChiselCAD panel (contains Diagnostics as a collapsible section)
    // ------------------------------------------------------------------
    if (m_showChiselPanel) {
        static const char* kSpinner[] = { "|", "/", "-", "\\" };
        int spinIdx = static_cast<int>(ImGui::GetTime() * 8.0) % 4;

        ImGui::Begin("ChiselCAD");

        ImGui::Text("File: %s", util::pathToUtf8(m_state.scadPath.filename()).c_str());

        if (m_isStlFile) {
            ImGui::TextDisabled("STL, view only");
            ImGui::Separator();
            ImGui::Text("%s facets | %s vertices",
                formatCount(m_stlTriCount).c_str(),
                formatCount(m_stlVertCount).c_str());
        } else {
            if (ImGui::Button("Reload"))
                reload();

            ImGui::Separator();

            bool prev = m_useManifoldSphere;
            ImGui::Checkbox("Manifold sphere", &m_useManifoldSphere);
            if (m_useManifoldSphere != prev) {
                m_meshBuilder.setUseManifoldSphere(m_useManifoldSphere);
                reload();
            }

            ImGui::Separator();

            switch (m_meshBuilder.phase()) {
                case BuildPhase::Idle:
                    ImGui::TextDisabled("Idle");
                    break;
                case BuildPhase::Parsing:
                    ImGui::Text("%s Parsing...", kSpinner[spinIdx]);
                    break;
                case BuildPhase::Evaluating:
                    ImGui::Text("%s Evaluating CSG...", kSpinner[spinIdx]);
                    break;
                case BuildPhase::Meshing:
                    ImGui::Text("%s Meshing (Manifold)...", kSpinner[spinIdx]);
                    break;
                case BuildPhase::Converting:
                    ImGui::Text("%s Converting...", kSpinner[spinIdx]);
                    break;
                case BuildPhase::Done:
                    ImGui::TextColored({0.5f, 1.0f, 0.5f, 1.0f}, "Render: %.3fs",
                        m_meshBuilder.elapsedMs() / 1000.0);
                    ImGui::Text("%s facets | %s vertices",
                        formatCount(m_meshBuilder.lastTriCount()).c_str(),
                        formatCount(m_meshBuilder.lastVertCount()).c_str());
                    ImGui::Text("Volume:  %.4f", m_meshBuilder.lastVolume());
                    ImGui::Text("Area:    %.4f", m_meshBuilder.lastSurfaceArea());
                    break;
                case BuildPhase::Error:
                    ImGui::TextColored({1.0f, 0.35f, 0.35f, 1.0f}, "Error, see Diagnostics");
                    break;
            }
        }

        ImGui::Separator();

        // Diagnostics — only relevant for .scad files
        if (!m_isStlFile) {
            ImGui::Separator();
            if (ImGui::CollapsingHeader("Diagnostics", ImGuiTreeNodeFlags_DefaultOpen))
                m_diagPanel.drawInline();
        }

        ImGui::End();
    }

    // ------------------------------------------------------------------
    // About modal
    // ------------------------------------------------------------------
    // Error modal
    if (!m_error.empty())
        ImGui::OpenPopup("Error");
    if (ImGui::BeginPopupModal("Error", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 35.0f);
        ImGui::TextUnformatted(m_error.c_str());
        ImGui::PopTextWrapPos();
        ImGui::Separator();
        if (ImGui::Button("OK", {80, 0})) {
            ImGui::CloseCurrentPopup();
            m_error.clear();
        }
        ImGui::EndPopup();
    }

    drawPrefsPopup();

    if (m_showAbout)
        ImGui::OpenPopup("About ChiselCAD");

    ImGui::SetNextWindowSize({340, 0}, ImGuiCond_Always);
    if (ImGui::BeginPopupModal("About ChiselCAD", nullptr,
                               ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove)) {
        ImGui::Text("ChiselCAD  v" CHISELCAD_VERSION);
        ImGui::TextDisabled("GPU-accelerated CSG modeler");
        ImGui::Separator();
        ImGui::BulletText("Vulkan 1.2");
        ImGui::BulletText("Dear ImGui");
        ImGui::BulletText("Manifold CSG");
        ImGui::BulletText("OpenSCAD .scad syntax");
        ImGui::Separator();
        if (ImGui::Button("Close", {80, 0})) {
            ImGui::CloseCurrentPopup();
            m_showAbout = false;
        }
        ImGui::EndPopup();
    }
}

// ---------------------------------------------------------------------------
// GLFW callbacks
// ---------------------------------------------------------------------------
void Application::onScroll(GLFWwindow* w, double, double y) {
    auto* app = static_cast<Application*>(glfwGetWindowUserPointer(w));
    app->redraw();
    if (!ImGui::GetIO().WantCaptureMouse) app->m_camera.onScroll(y);
}

void Application::onMouseButton(GLFWwindow* w, int button, int action, int) {
    auto* app = static_cast<Application*>(glfwGetWindowUserPointer(w));
    app->redraw();
    if (!ImGui::GetIO().WantCaptureMouse) app->m_camera.onMouseButton(button, action);
}

void Application::onMouseMove(GLFWwindow* w, double x, double y) {
    auto* app = static_cast<Application*>(glfwGetWindowUserPointer(w));
    app->redraw();
    if (!ImGui::GetIO().WantCaptureMouse) app->m_camera.onMouseMove(x, y);
}

void Application::onKey(GLFWwindow* w, int key, int /*scancode*/, int action, int mods) {
    auto* app = static_cast<Application*>(glfwGetWindowUserPointer(w));
    app->redraw();
    if (action != GLFW_PRESS) return;
    if (ImGui::GetIO().WantCaptureKeyboard) return;

    if (mods & (GLFW_MOD_CONTROL | GLFW_MOD_ALT | GLFW_MOD_SUPER)) {
        // Handled in the main loop, because a dialog can call these functions again.
        if (key == GLFW_KEY_O && mods == GLFW_MOD_CONTROL)
            app->m_openRequested = true;
        return;
    }

    using NV = render::Camera::NamedView;
    switch (key) {
        case GLFW_KEY_R: app->m_reloadRequested = true; break;
        case GLFW_KEY_F: app->fitToView(); break;
        case GLFW_KEY_1: app->m_camera.setNamedView(NV::Front);     break;
        case GLFW_KEY_2: app->m_camera.setNamedView(NV::Back);      break;
        case GLFW_KEY_3: app->m_camera.setNamedView(NV::Right);     break;
        case GLFW_KEY_4: app->m_camera.setNamedView(NV::Left);      break;
        case GLFW_KEY_5: app->m_camera.setNamedView(NV::Top);       break;
        case GLFW_KEY_6: app->m_camera.setNamedView(NV::Bottom);    break;
        case GLFW_KEY_7: app->m_camera.setNamedView(NV::Isometric); break;
        case GLFW_KEY_P: app->m_presentationMode = !app->m_presentationMode; break;
        default: break;
    }
}

void Application::onOther(GLFWwindow* w) {
    static_cast<Application*>(glfwGetWindowUserPointer(w))->redraw();
}

void Application::onFramebufferResize(GLFWwindow* w, int, int) {
    auto* app = static_cast<Application*>(glfwGetWindowUserPointer(w));
    app->m_resized = true;
}

} // namespace chisel::app
