#pragma once

#include <cmath>
#include <string>

namespace main_skin {

// 主皮肤的设计坐标：宽度 1500；高度方向仍用 844 作为自绘控件的基础网格，
// 但窗口/皮肤实际高度在 2026-12-05 用户定稿后增加为 872（三步卡片四段间距 24px）。
// 运行时不直接使用这些值绘制，而是经 X/Y/W/H 按当前 DPI 缩放。
inline constexpr int kWidth = 1500;
inline constexpr int kHeight = (kWidth * 1152 + 2047 / 2) / 2047;  // 844：设计网格
// 2026-12-09 用户定稿：标题栏在 100% 下增高 19px（设计 31），
// 标题栏内容再上浮 7px（设计 11）；窗口总高度 872 → 903。
inline constexpr int kWindowHeight = 903;                          // 实际窗口高度

// Measurements taken from the original 1024×576 layout grid.
constexpr int AX(int px) { return (px * kWidth + 512) / 1024; }
constexpr int AY(int px) { return (px * kHeight + 288) / 576; }
inline constexpr int kCaptionHeightDesign = 78;
inline constexpr int kCornerDiameterDesign = 25;
inline constexpr int kAtlasHeight = kHeight + AY(42);

// 主窗口曲线（用户 2026-11-30 定稿；2026-12-02 装饰条换成 30px 版本）：
//   96 DPI（100%）→ 874×556（保持同一 y 比例；标题栏 +19px）
//   192 DPI（200%）→ 1500×903（三步卡片间距 24px；标题栏 +31 设计）
// 目标图的宽高比与原稿不同，因此 x/y 使用独立比例；字体取几何平均，保持字形不变。
inline constexpr double kScaleX100 = 874.0 / 1500.0;
inline constexpr double kScaleY100 = 520.0 / 844.0;
inline constexpr double kScaleF100 = 0.64;
inline constexpr double kScaleX200 = 1.0;
inline constexpr double kScaleY200 = 1.0;
inline constexpr double kScaleF200 = 1.0;
inline constexpr double kMinScale = 0.45;
inline constexpr double kMaxScale = 2.0;

struct Scale3 {
    double x = 1.0;
    double y = 1.0;
    double font = 1.0;
};

inline Scale3 ScaleForDpi(int dpi) {
    if (dpi <= 0) dpi = 96;
    double t = static_cast<double>(dpi) / 96.0 - 1.0;  // 0 = 100%, 1 = 200%
    if (t < -0.5) t = -0.5;
    Scale3 s;
    s.x = kScaleX100 + (kScaleX200 - kScaleX100) * t;
    s.y = kScaleY100 + (kScaleY200 - kScaleY100) * t;
    s.font = kScaleF100 + (kScaleF200 - kScaleF100) * t;
    if (s.x < kMinScale) s.x = kMinScale;
    if (s.y < kMinScale) s.y = kMinScale;
    if (s.font < kMinScale) s.font = kMinScale;
    if (s.x > kMaxScale) s.x = kMaxScale;
    if (s.y > kMaxScale) s.y = kMaxScale;
    if (s.font > kMaxScale) s.font = kMaxScale;
    return s;
}

// 由 ui_skin.cpp 在启动时设置；X/Y/W/H 都读这一组比例。
void SetScale(const Scale3& scale);
Scale3 Scale();

int W();
int H();
int CaptionHeight();
int CornerDiameter();

// X/Y：设计稿坐标 → 当前 DPI 下的物理像素。
// AX/AY：设计稿坐标本身，只用于从 1500×844 图集里取源区域，不能缩放。
int X(int px);
int Y(int px);

// 把 1500×844 皮肤 XML 的几何/字号属性按 x/y/font 缩放；文本值保持原样。
std::wstring ScaleSkinXml(const std::wstring& xml, double sx, double sy, double sf);

}  // namespace main_skin
