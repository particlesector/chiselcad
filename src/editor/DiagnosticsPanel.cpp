#include "DiagnosticsPanel.h"

#include "ExternalEditor.h"
#include "util/PathUtf8.h"

#include <algorithm>
#include <imgui.h>
#include <string>

namespace chisel::editor {

void DiagnosticsPanel::setDiagnostics(std::vector<chisel::lang::Diagnostic> diags) {
    m_diags = std::move(diags);
}

void DiagnosticsPanel::setScadPath(std::filesystem::path path) {
    m_scadPath = std::move(path);
}

void DiagnosticsPanel::drawInline() {
    if (m_diags.empty()) {
        ImGui::TextColored({0.4f, 1.0f, 0.4f, 1.0f}, "No errors.");
        return;
    }

    for (int i = 0; i < static_cast<int>(m_diags.size()); ++i) {
        const auto& d = m_diags[i];
        ImVec4 col = (d.level == chisel::lang::DiagLevel::Error)
            ? ImVec4{1.0f, 0.3f, 0.3f, 1.0f}   // red
            : (d.level == chisel::lang::DiagLevel::Info)
            ? ImVec4{0.3f, 0.9f, 0.9f, 1.0f}   // cyan — echo() output
            : ImVec4{1.0f, 0.8f, 0.3f, 1.0f};  // yellow — warnings

        ImGui::PushStyleColor(ImGuiCol_Text, col);

        // Diagnostics with no file and no source location are runtime warnings
        // (e.g. geometry analysis) — show as plain text with no line:col prefix.
        const bool isRuntimeWarning = d.filePath.empty() &&
                                      d.loc == (chisel::lang::SourceLoc{});

        if (isRuntimeWarning) {
            ImGui::PushTextWrapPos(0.0f); // at the edge of the panel
            ImGui::TextUnformatted(d.message.c_str());
            ImGui::PopTextWrapPos();
        } else {
            const std::string text = std::to_string(d.loc.line + 1) + ":" +
                                     std::to_string(d.loc.col + 1) + ": " + d.message;

            // A Selectable can't wrap its own label, so the text is drawn on top of an empty one.
            const float width = std::max(ImGui::GetContentRegionAvail().x, 1.0f);
            const float height = ImGui::CalcTextSize(text.c_str(), nullptr, false, width).y;
            const ImVec2 pos = ImGui::GetCursorScreenPos();
            ImGui::PushID(i);
            const bool clicked = ImGui::Selectable("##diag", false, 0, {0.0f, height});
            ImGui::PopID();
            const bool hovered = ImGui::IsItemHovered();
            ImGui::GetWindowDrawList()->AddText(nullptr, 0.0f, pos, ImGui::GetColorU32(ImGuiCol_Text),
                                                text.c_str(), nullptr, width);

            if (clicked) {
                std::filesystem::path filePath =
                    d.filePath.empty() ? m_scadPath : util::utf8ToPath(d.filePath);
                if (!filePath.empty())
                    openInExternalEditor(filePath,
                        static_cast<int>(d.loc.line + 1),
                        static_cast<int>(d.loc.col + 1));
            }
            if (hovered)
                ImGui::SetTooltip("Click to open in editor");
        }

        ImGui::PopStyleColor();
    }
}

void DiagnosticsPanel::draw() {
    ImGui::Begin("Diagnostics");
    drawInline();
    ImGui::End();
}

} // namespace chisel::editor
