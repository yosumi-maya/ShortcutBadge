# 快捷方式角标

双击 `dist\ShortcutBadge.exe` 启动。适用于 Windows 10 / 11 x64，需要 [.NET 8 Desktop Runtime x64](https://dotnet.microsoft.com/download/dotnet/8.0)。

1. 拖入图片、快捷方式或 EXE，或点击「选择文件…」。支持 PNG、JPEG、BMP、GIF、TIFF、ICO、LNK、URL 和 EXE。快捷方式和 EXE 只提取主图标。WebP 需要系统安装解码器。GIF 和多页 TIFF 使用第一帧。
2. 拖动「角标填充」滑块，实时预览替换后的桌面效果。比例范围为 Windows 角标绘制区域宽度的 10% 到 100%，默认 50%。预览按桌面中等图标估算，切换桌面图标大小后实际比例可能不同。点击「应用角标」并允许管理员操作。默认会重启资源管理器，任务栏会短暂消失，打开的资源管理器窗口也可能关闭。
3. 点击「一键还原」可恢复第一次替换前的设置。若桌面图标尚未更新，请注销并重新登录。

应用采用 Windows Explorer 的 [Shell Icons 29 设置](https://www.winhelponline.com/blog/remove-modify-shortcut-overlay-windows/)，源图片和快捷方式可以在应用后移动。

使用 .NET 8 SDK 构建 x64 发布版。

```powershell
dotnet publish -c Release -r win-x64 --self-contained false -p:PublishSingleFile=true -p:EnableSingleFileAnalyzer=false -p:DebugType=None -o dist
```
