#pragma once
#include <string>

// Hooks IDXGISwapChain::Present / ResizeBuffers and ID3D12CommandQueue::ExecuteCommandLists
// to draw an ImGui overlay on top of the game.
namespace render {
bool Install();
void Uninstall();

// Makes sure the font atlas can display `utf8` (adds missing characters from Windows fonts).
// Call from the render thread, e.g. while drawing.
void RequestGlyphs(const std::string& utf8);
}  // namespace render
