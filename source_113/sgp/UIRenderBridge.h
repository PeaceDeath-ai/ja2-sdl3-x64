#pragma once
// UIRenderBridge.h — SDL-free interface between Game/Tactical/Strategic UI and the GPU OLED composer.

#include <cstdint>

enum UIPanelStyle : uint32_t
{
    UI_STYLE_OLED_GLASS     = 0, // Frosted dark OLED glass card with subtle rim + drop shadow
    UI_STYLE_OLED_ACTIVE    = 1, // Active/focused OLED card with animated neon border sheen
    UI_STYLE_OLED_BAR       = 2, // Segmented/smooth glowing neon meter (HP / 50-AP / Stamina)
    UI_STYLE_OLED_BACKDROP  = 3, // Fullscreen animated dark tactical atmosphere (themes via segments)
    UI_STYLE_OLED_BLUR_ONLY = 4, // Blurred darkened live backdrop behind modal screens & Laptop
    UI_STYLE_OLED_RADIAL    = 5, // Circular OLED button / segmented radial wheel menu (segments = slices, progress = hovered angle 0..1)
    UI_STYLE_OLED_RETICLE   = 6  // Animated tactical holographic reticle (progress = accuracy 0..1, segments = aim clicks)
};

struct UIPanelDesc
{
    float x, y, w, h;                          // Canvas logical coordinates
    float cornerRadius;                        // Corner radius in canvas pixels
    float alpha;                               // Glass fill opacity (0..1)
    float borderR, borderG, borderB, borderA;  // Border / neon rim color
    float accentR, accentG, accentB, accentA;  // Top sheen / progress fill color
    float progress;                            // 0..1 fill level or glow intensity
    float style;                               // (float)UIPanelStyle
    float segments;                            // Optional divider segments for neon bars
    float pad;
};

void UIRenderBridgeBeginFrame();
void UIRenderBridgePushPanel(const UIPanelDesc& panel);

// Upload/update an optional 32-bit B8G8R8A8 base scene (e.g. zoomable full-screen strategic map or HD menu art)
// rendered underneath the GPU OLED glass and CPU UI overlay layers when world pass is inactive.
void UIRenderBridgeSetBaseScene(const void* pBGRA, int srcW, int srcH, int srcPitch,
                                float dstX, float dstY, float dstW, float dstH);
void UIRenderBridgeClearBaseScene();

// Drop the cached tactical world snapshot. Non-tactical screens (strategic map, menus, laptop)
// must call this so the last rendered sector frame can never resurrect behind their wallpaper.
void UIRenderBridgeClearWorldSnapshot();

bool UIRenderBridgeSetThemedBackdrop(const char* name, float screenW, float screenH);
bool UIRenderBridgeBlitThemedBackdropToSurface(const char* name, unsigned int uiDestSurface);
void UIRenderBridgePushModalBackdrop(float screenW, float screenH,
                                     float cardX = 0.0f, float cardY = 0.0f, float cardW = 0.0f, float cardH = 0.0f,
                                     float themeId = 3.0f);

void UIRenderBridgeSetCanvasFocus(int focusX, int focusY, int focusW, int focusH);
void UIRenderBridgeGetCanvasFocus(int* pFocusX, int* pFocusY, int* pFocusW, int* pFocusH);
