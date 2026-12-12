using System.IO;
using System.Runtime.InteropServices;
using System.Windows;
using System.Windows.Interop;
using System.Windows.Media;
using System.Windows.Media.Imaging;

namespace ShortcutBadge;

internal static partial class IconImages
{
    private const uint ShgfiSysIconIndex = 0x00004000;
    private const uint IldTransparent = 0x00000001;
    private static readonly int[] Sizes = [16, 20, 24, 32, 40, 48, 64, 96, 128, 256];
    internal const string Filter = "图片、快捷方式和程序|*.png;*.jpg;*.jpeg;*.jfif;*.bmp;*.gif;*.ico;*.tiff;*.tif;*.webp;*.lnk;*.url;*.exe";

    internal static BitmapSource Read(string path)
    {
        var extension = Path.GetExtension(path).ToLowerInvariant();
        if (extension is ".lnk" or ".url" or ".exe")
        {
            // The shell can add the shortcut overlay when returning an HICON directly.
            // Read the base entry from the system image list without an overlay index.
            if (!File.Exists(path))
                throw new FileNotFoundException("图标来源文件不存在或无法访问。", path);
            nint imageList = SHGetFileInfo(path, 0, out var info, (uint)Marshal.SizeOf<ShellFileInfo>(), ShgfiSysIconIndex);
            nint icon = imageList == nint.Zero ? nint.Zero : ImageList_GetIcon(imageList, info.IconIndex, IldTransparent);
            if (icon == nint.Zero)
                throw new IOException("Windows 无法读取此文件的主图标。");
            return ReadHandle(icon);
        }

        using var stream = File.OpenRead(path);
        if (stream.Length > 64 * 1024 * 1024)
            throw new IOException("请选择小于 64 MB 的图片。");
        var decoder = BitmapDecoder.Create(stream, BitmapCreateOptions.PreservePixelFormat, BitmapCacheOption.OnDemand);
        var frame = decoder is IconBitmapDecoder
            ? decoder.Frames.MaxBy(image => (long)image.PixelWidth * image.PixelHeight)!
            : decoder.Frames[0];
        if ((long)frame.PixelWidth * frame.PixelHeight > 32_000_000)
            throw new IOException("请选择不超过 3200 万像素的图片。");
        return Render(frame, 256, 256);
    }

    internal static BitmapSource Extract(string path, int index, int size)
    {
        var icons = new nint[1];
        PrivateExtractIcons(path, index, size, size, icons, new uint[1], 1, 0);
        if (icons[0] == nint.Zero)
            throw new IOException("无法读取图标。");
        return ReadHandle(icons[0]);
    }

    private static BitmapSource ReadHandle(nint handle)
    {
        try
        {
            var image = Imaging.CreateBitmapSourceFromHIcon(handle, Int32Rect.Empty, BitmapSizeOptions.FromEmptyOptions());
            image.Freeze();
            return image;
        }
        finally
        {
            DestroyIcon(handle);
        }
    }

    private static BitmapSource Render(BitmapSource source, int size, int badgeSize)
    {
        var visual = new DrawingVisual();
        RenderOptions.SetBitmapScalingMode(visual, BitmapScalingMode.HighQuality);
        double scale = (double)badgeSize / Math.Max(source.PixelWidth, source.PixelHeight);
        double width = source.PixelWidth * scale;
        double height = source.PixelHeight * scale;
        using (var drawing = visual.RenderOpen())
            drawing.DrawImage(source, new Rect((badgeSize - width) / 2, size - badgeSize + (badgeSize - height) / 2, width, height));
        var bitmap = new RenderTargetBitmap(size, size, 96, 96, PixelFormats.Pbgra32);
        bitmap.Render(visual);
        bitmap.Freeze();
        return bitmap;
    }

    internal static BitmapSource RenderBadge(BitmapSource image, int canvasSize, int percent)
    {
        int badgeSize = (int)Math.Round(canvasSize * percent / 100.0);
        return Render(image, canvasSize, badgeSize);
    }

    internal static void WriteIco(Stream destination, BitmapSource image, int percent)
    {
        var frames = Sizes.Select(size => EncodeFrame(RenderBadge(image, size, percent), size)).ToArray();
        using var writer = new BinaryWriter(destination, System.Text.Encoding.UTF8, leaveOpen: true);
        writer.Write((ushort)0);
        writer.Write((ushort)1);
        writer.Write((ushort)frames.Length);
        int offset = 6 + 16 * frames.Length;
        for (int i = 0; i < frames.Length; i++)
        {
            writer.Write((byte)(Sizes[i] % 256));
            writer.Write((byte)(Sizes[i] % 256));
            writer.Write((ushort)0);
            writer.Write((ushort)1);
            writer.Write((ushort)32);
            writer.Write(frames[i].Length);
            writer.Write(offset);
            offset += frames[i].Length;
        }
        foreach (byte[] frame in frames)
            writer.Write(frame);
    }

    private static byte[] EncodeFrame(BitmapSource bitmap, int size)
    {
        // Store classic 32-bit DIB frames with an AND mask for shell compatibility.
        var straightAlpha = new FormatConvertedBitmap(bitmap, PixelFormats.Bgra32, null, 0);
        int stride = size * 4;
        int maskStride = (size + 31) / 32 * 4;
        var pixels = new byte[stride * size];
        var mask = new byte[maskStride * size];
        straightAlpha.CopyPixels(pixels, stride, 0);
        using var stream = new MemoryStream();
        using var writer = new BinaryWriter(stream);
        writer.Write(40);
        writer.Write(size);
        writer.Write(size * 2);
        writer.Write((ushort)1);
        writer.Write((ushort)32);
        writer.Write(0);
        writer.Write(pixels.Length + mask.Length);
        writer.Write(new byte[16]);
        for (int row = size - 1; row >= 0; row--)
        {
            writer.Write(pixels, row * stride, stride);
            for (int x = 0; x < size; x++)
                if (pixels[row * stride + x * 4 + 3] == 0)
                    mask[(size - 1 - row) * maskStride + x / 8] |= (byte)(0x80 >> (x % 8));
        }
        writer.Write(mask);
        return stream.ToArray();
    }

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    private struct ShellFileInfo
    {
        private nint icon;
        internal int IconIndex;
        private uint attributes;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 260)] private string displayName;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 80)] private string typeName;
    }

    [DllImport("shell32.dll", CharSet = CharSet.Unicode)]
    private static extern nint SHGetFileInfo(string path, uint attributes, out ShellFileInfo info, uint size, uint flags);
    [DllImport("comctl32.dll")]
    private static extern nint ImageList_GetIcon(nint imageList, int index, uint flags);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern uint PrivateExtractIcons(string path, int index, int width, int height, nint[] icons, uint[] ids, uint count, uint flags);
    [DllImport("user32.dll")]
    private static extern bool DestroyIcon(nint icon);
}
