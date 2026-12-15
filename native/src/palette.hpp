#pragma once

namespace vc {
// The OpenGL client and Windows tray share the same color definitions.
template<class Color, Color (*rgb)(unsigned)>
struct Palette {
    bool dark;
    Color canvas=rgb(dark?0x101b26:0xf2f7fc);
    Color paper=rgb(dark?0x192836:0xffffff);
    Color ink=rgb(dark?0xeff6ff:0x142e47);
    Color muted=rgb(dark?0xacbfd0:0x536b81);
    Color line=rgb(dark?0x324a5d:0xdce8f1);
    Color accent=rgb(dark?0x67e8f2:0x00788a);
    Color tint=rgb(dark?0x164555:0xdff6f8);
    Color green=rgb(dark?0x60dfbc:0x087957);
    Color red=rgb(dark?0xff8da4:0xb32e49);
    Color subtle=rgb(dark?0x122131:0xf2f8fc);
    Color disabled=rgb(dark?0x273947:0xe7edf3);
    Color onSolid=rgb(dark?0x092536:0xffffff);
    Color hover=rgb(dark?0x254b60:0xd6f2f7);
    Color pressed=rgb(dark?0x285a6e:0xbfe8ef);
    Color primaryHover=rgb(dark?0x9ff6fc:0x006476);
    Color primaryPressed=rgb(dark?0x44c5d2:0x005565);
    Color dangerHover=rgb(dark?0xffb0c0:0x99203c);
    Color dangerPressed=rgb(dark?0xf57992:0x802039);
    Color dangerTile=rgb(dark?0x462939:0xffeff3);
    Color successTile=rgb(dark?0x143e39:0xe5f8f0);
    Color drop=rgb(dark?0x102332:0xedf9fc);
};
inline constexpr unsigned navy=0x10253d, mint=0x67e8f2;
}
