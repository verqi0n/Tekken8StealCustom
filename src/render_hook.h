#pragma once

// Hooks IDXGISwapChain::Present / ResizeBuffers and ID3D12CommandQueue::ExecuteCommandLists
// to draw an ImGui overlay on top of the game.
namespace render {
bool Install();
void Uninstall();
}
