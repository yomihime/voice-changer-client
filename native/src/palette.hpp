#pragma once

namespace vc {
// The OpenGL client and Windows tray share the same color definitions.
// Cherry, grape, mint, sky and honey. Stored indices are shared by light and dark modes.
struct Accent {
    int base, light, wash, shade, hover, nightHover, strong, soft, nav, active, background;
};
inline constexpr Accent accents[]{
    {0xbf326b,0xffa6ca,0xffe7f0,0x562940,0xffd9e9,0x66344d,0xa72457,0xffc5df,0x36223b,0x603454,0xfff6fa},
    {0x7643be,0xd3b5ff,0xefe6ff,0x433061,0xe6d8ff,0x513a72,0x6032a1,0xe5ceff,0x28213f,0x4d3873,0xf8f6ff},
    {0x007662,0x71e7cc,0xdbf8ee,0x164840,0xcbf1e7,0x20564e,0x006052,0xa5f8e3,0x103436,0x20554e,0xf2fbf8},
    {0x126eae,0x8fd6ff,0xe0f2ff,0x193f5d,0xd0ebff,0x24506b,0x115d90,0xb7eaff,0x142b44,0x244c70,0xf2f8ff},
    {0x875400,0xffda64,0xffefb4,0x51401a,0xffe48b,0x665021,0x6e4300,0xffe99a,0x392c20,0x655026,0xfffbee}
};
inline constexpr int accentCount=int(sizeof(accents)/sizeof(accents[0]));
inline int accentIndex=0;
template<class Color, Color (*rgb)(unsigned)>
struct Palette {
    bool dark;
    Accent tone=accents[accentIndex];
    Color canvas=rgb(dark?0x151824:tone.background);
    Color paper=rgb(dark?0x192836:0xffffff);
    Color ink=rgb(dark?0xeff6ff:0x142e47);
    Color muted=rgb(dark?0xacbfd0:0x536b81);
    Color line=rgb(dark?0x324a5d:0xdce8f1);
    Color accent=rgb(dark?tone.light:tone.base);
    Color tint=rgb(dark?tone.shade:tone.wash);
    Color green=rgb(dark?0x60dfbc:0x087957);
    Color red=rgb(dark?0xff8da4:0xb32e49);
    Color subtle=rgb(dark?0x122131:0xf2f8fc);
    Color disabled=rgb(dark?0x273947:0xe7edf3);
    Color onSolid=rgb(dark?0x092536:0xffffff);
    Color hover=rgb(dark?tone.nightHover:tone.hover);
    Color pressed=rgb(dark?tone.shade:tone.wash);
    Color primaryHover=rgb(dark?tone.soft:tone.strong);
    Color primaryPressed=rgb(dark?tone.light:tone.base);
    Color dangerHover=rgb(dark?0xffb0c0:0x99203c);
    Color dangerPressed=rgb(dark?0xf57992:0x802039);
    Color dangerTile=rgb(dark?0x462939:0xffeff3);
    Color successTile=rgb(dark?0x143e39:0xe5f8f0);
    Color drop=rgb(dark?tone.shade:tone.background);
};

}
