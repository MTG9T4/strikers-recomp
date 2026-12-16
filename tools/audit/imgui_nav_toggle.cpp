// SPDX-License-Identifier: GPL-3.0-or-later
// ImGui 1.91.9b, gamepad then keyboard (test_pc_features.py): a tap of the pad's menu button (ImGuiKey_NavGamepadMenu,
// our pad's left face button) leaves NavWindowingToggleLayer on with NavWindowingToggleKey = ImGuiKey_None; the next
// keyboard key that makes the keyboard the nav source sends NavUpdateWindowing to IsKeyReleased(ImGuiKey_None), whose
// assertion ended the game (0.2.3 player reports, in the F1 menu and its Settings).
// pc_overlay.cpp gives the toggle key a value when it makes the context.
// Exit 0: no assertion. With an assertion the CRT's abort() ends the program (exit 3).
#include <stdio.h>
#include <stdlib.h>
#include "imgui.h"
#include "imgui_internal.h"

static void frame(ImGuiIO &io, bool window) {
    io.DisplaySize = ImVec2(640, 480);
    io.DeltaTime = 1.0f / 60;
    ImGui::NewFrame();
    if (window) { ImGui::Begin("Settings"); ImGui::Button("Save"); ImGui::End(); }
    ImGui::EndFrame();
}

int main(int argc, char **argv) {
    bool fix = argc > 1 && atoi(argv[1]);
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    unsigned char *pixels; int w, h; io.Fonts->GetTexDataAsRGBA32(&pixels, &w, &h);
    if (fix) GImGui->NavWindowingToggleKey = ImGuiKey_LeftAlt;     // the same line as pc_overlay.cpp
    frame(io, true); frame(io, true);
    // a tap of the pad's menu button while the window has focus
    io.AddKeyEvent(ImGuiKey_GamepadFaceLeft, true);  frame(io, true);
    io.AddKeyEvent(ImGuiKey_GamepadFaceLeft, false); frame(io, true);
    printf("after the pad: toggle layer %d, toggle key %d, input source %d\n", GImGui->NavWindowingToggleLayer,
           (int)GImGui->NavWindowingToggleKey, (int)GImGui->NavInputSource);
    // then a keyboard key, as a player at the keyboard
    io.AddKeyEvent(ImGuiKey_DownArrow, true);  frame(io, true);
    io.AddKeyEvent(ImGuiKey_DownArrow, false); frame(io, true);
    frame(io, true);
    printf("nav toggle, gamepad then keyboard (%s): no assertion\n", fix ? "with the fix" : "without the fix");
    ImGui::DestroyContext();
    return 0;
}
