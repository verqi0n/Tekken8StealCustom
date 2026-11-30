#pragma once

namespace ui {
void ApplyStyle(float scale);
// Called every frame before deciding whether to draw (handles the toggle key).
void Tick();
bool IsVisible();
// True when something has to be drawn this frame (main window or the startup hint).
bool WantsRender();
void Draw();
}  // namespace ui
