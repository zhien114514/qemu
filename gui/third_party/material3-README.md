# Material 3 ExpressionUI for Dear ImGui

A small C++ helper layer and runnable Win32/DX11 demo for Material 3 Expressive-inspired ImGui surfaces.

## Build the demo

From this directory in PowerShell:

```powershell
./build_demo.ps1
```

The script uses the repository's `imgui-master` checkout and writes `release/Material3ExpressionUI.exe`.

## Use the helper layer

Copy `material3_expression_ui.h` into your project, include Dear ImGui first (or make its include directory visible), then:

```cpp
#include "imgui.h"
#include "material3_expression_ui.h"

// Once after ImGui::CreateContext(), and again after changing the palette:
ExpressionUI::SetDark(true); // false selects the light palette
ExpressionUI::ApplyTheme();

// In your normal ImGui frame:
if (ExpressionUI::BeginCard("settings-card", ImVec2(320, 180))) {
    ExpressionUI::Eyebrow("APPEARANCE");
    static bool enabled = true;
    ExpressionUI::Toggle("Enable preview", &enabled);
    ExpressionUI::Button("Apply", ImVec2(120, 40), true);
}
ExpressionUI::EndCard();
```

The helpers provide dark/light semantic palettes, theme setup, filled/tonal/outlined/text buttons, nav items, chips, a toggle, text fields, cards, metric text, and eyebrow labels. They do not own a renderer or input backend; pair them with any Dear ImGui backend your application already uses.

## Motion

Interactive components use frame-rate-independent exponential easing for hover, press, selected-chip, navigation and toggle transitions. The demo also includes a fade/slide page transition and animated progress bars.

```cpp
ExpressionUI::SetMotionEnabled(true); // disable for accessibility or low-power UIs
ExpressionUI::AnimatedProgressBar("upload", upload_fraction, ImVec2(240, 8));
```
