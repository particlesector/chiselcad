#pragma once
#include "AppState.h"
#include "Config.h"
#include "FileDialog.h"
#include "MeshBuilder.h"
#include "editor/DiagnosticsPanel.h"
#include "editor/FileWatcher.h"
#include "export/StlExporter.h"
#include "import/StlImporter.h"
#include "render/Camera.h"
#include "render/GpuMesh.h"
#include "render/Pipeline.h"
#include "render/Renderer.h"
#include "render/Swapchain.h"
#include "render/VmaAllocator.h"
#include "render/VulkanContext.h"
#include <filesystem>
#include <memory>
#include <string>
#include <glm/glm.hpp>

struct GLFWwindow;

namespace chisel::app {

// ---------------------------------------------------------------------------
// Application — owns all subsystems and runs the main loop.
// ---------------------------------------------------------------------------
class Application {
public:
    explicit Application(std::filesystem::path scadPath);
    ~Application();

    void run();

private:
    void initWindow();
    void initVulkan();
    void initImGui();
    void shutdownImGui();

    // Makes a script the current one: builds it, now and whenever it changes.
    void openScript(const std::filesystem::path& path);
    void setMeshBounds(const std::vector<render::Vertex>& verts);
    void clearMesh();

    // ImGui drawing
    void drawMenuBar();
    void drawImGui();
    void drawPrefsPopup();

    // Camera / file helpers
    void fitToView();
    void openFile();  // asks which
    void exportStl(); // asks where to
    void openPath(const std::filesystem::path& path, bool keepView = false);
    void writeStl(std::filesystem::path outPath);
    void loadStlFile(const std::filesystem::path& path, bool keepView = false);
    void reload(); // the current file, if any

    // Nothing is drawn while nothing changes. Draws for a moment, e.g. after input.
    void redraw();
    bool needsFrame() const;

    // Snapshot of m_camera for $vpr/$vpt/$vpd, passed to each requestBuild()
    // call so a build reflects the camera as of when the build was queued
    // (matching OpenSCAD: these vars update on render, not on every mouse
    // drag). No roll in this camera model, so vpr[1] is always 0; vpr[0]/
    // vpr[2] map from pitch/yaw the same way OpenSCAD's own vpr[0]
    // (elevation, 0=horizon/90=top-down) and vpr[2] (azimuth) behave.
    ViewportState currentViewport() const;

    // GLFW callbacks (static → forward to instance)
    static void onScroll(GLFWwindow* w, double x, double y);
    static void onMouseButton(GLFWwindow* w, int button, int action, int mods);
    static void onMouseMove(GLFWwindow* w, double x, double y);
    static void onKey(GLFWwindow* w, int key, int scancode, int action, int mods);
    static void onOther(GLFWwindow* w);
    static void onFramebufferResize(GLFWwindow* w, int width, int height);

    Config                             m_config;
    AppState                           m_state;
    GLFWwindow*                        m_window      = nullptr;
    bool                               m_resized     = false;
    bool                               m_minimised   = false;
    double                             m_drawUntil   = 1.0; // for the first second

    render::VulkanContext              m_ctx;
    render::VmaWrapper                 m_vma;
    render::Swapchain                  m_swapchain;
    render::Pipeline                   m_pipeline;
    render::Renderer                   m_renderer;
    render::Camera                     m_camera;

    MeshBuilder                          m_meshBuilder;
    bool                                 m_useManifoldSphere = false;
    std::unique_ptr<editor::FileWatcher> m_watcher;
    editor::DiagnosticsPanel             m_diagPanel;

    // Render mode
    render::RenderMode m_renderMode = render::RenderMode::Solid;

    // Last successfully built/loaded mesh (kept for STL export)
    std::vector<render::Vertex>   m_meshVerts;
    std::vector<uint32_t>         m_meshIndices;
    // Prefix of m_meshIndices that's real model geometry, excluding any
    // '%'-tagged background/reference roots appended after it (see
    // BuildResult::realIndexCount) — exportStl() only writes this prefix.
    uint32_t                      m_realIndexCount = 0;
    // What exportStl() writes instead if top-level objects overlap — see
    // BuildResult::mergedVerts.
    std::vector<render::Vertex> m_mergedVerts;
    std::vector<uint32_t> m_mergedIndices;

    // True when the current file is a loaded STL (no build pipeline)
    bool     m_isStlFile    = false;
    uint32_t m_stlTriCount  = 0;
    uint32_t m_stlVertCount = 0;

    // Mesh bounds (updated on each successful build)
    glm::vec3 m_meshBoundsMin{0.0f, 0.0f, 0.0f};
    glm::vec3 m_meshBoundsMax{1.0f, 1.0f, 1.0f};
    bool      m_hasMeshBounds = false;
    bool      m_firstMesh     = true;

    // Presentation mode — auto-orbits the camera at a fixed angular speed
    bool   m_presentationMode = false;
    double m_lastFrameTime    = 0.0;

    // UI state
    bool      m_showChiselPanel = true;
    bool      m_showAbout       = false;
    bool      m_showPrefs       = false;
    float     m_fontScale       = 1.0f;

    // Error shown in a modal
    std::string m_error;

    FileDialog m_fileDialog;
    // Set by keys, for the main loop
    bool m_openRequested   = false;
    bool m_reloadRequested = false;

    VkDescriptorPool                   m_imguiPool   = VK_NULL_HANDLE;
};

} // namespace chisel::app
