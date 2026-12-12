#include "paint.h"

#include <commctrl.h>
#include <gdiplus.h>
#include <shellapi.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cwctype>

namespace badge {
using Microsoft::WRL::ComPtr;
using namespace Gdiplus;

namespace {
void Check(HRESULT result) {
    if (FAILED(result)) Fail(L"无法读取图像。", static_cast<DWORD>(result));
}

ComPtr<IWICImagingFactory> MakeFactory() {
    ComPtr<IWICImagingFactory> factory;
    Check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                           IID_PPV_ARGS(factory.GetAddressOf())));
    return factory;
}

std::wstring Extension(const fs::path& file) {
    std::wstring value = file.extension().wstring();
    std::transform(value.begin(), value.end(), value.begin(), [](wchar_t ch) {
        return static_cast<wchar_t>(std::towlower(ch));
    });
    return value;
}

Image CopyImage(IWICImagingFactory* factory, IWICBitmapSource* source) {
    UINT width = 0, height = 0;
    Check(source->GetSize(&width, &height));
    if (!width || !height || static_cast<uint64_t>(width) * height > 32'000'000)
        throw Error{L"请选择不超过 3200 万像素的图片。"};

    ComPtr<IWICBitmapScaler> scaler;
    if (std::max(width, height) > 256) {
        const double ratio = 256.0 / std::max(width, height);
        width = std::max(1u, static_cast<UINT>(std::lround(width * ratio)));
        height = std::max(1u, static_cast<UINT>(std::lround(height * ratio)));
        Check(factory->CreateBitmapScaler(scaler.GetAddressOf()));
        Check(scaler->Initialize(source, width, height, WICBitmapInterpolationModeFant));
        source = scaler.Get();
    }

    ComPtr<IWICFormatConverter> converted;
    Check(factory->CreateFormatConverter(converted.GetAddressOf()));
    Check(converted->Initialize(source, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
                                nullptr, 0, WICBitmapPaletteTypeCustom));
    Image image{static_cast<int>(width), static_cast<int>(height), std::vector<BYTE>(width * height * 4)};
    Check(converted->CopyPixels(nullptr, width * 4, static_cast<UINT>(image.pixels.size()), image.pixels.data()));
    return image;
}

Image DecodeIconHandle(HICON raw) {
    if (!raw) throw Error{L"Windows 无法读取此文件的主图标。"};
    const std::unique_ptr<std::remove_pointer_t<HICON>, decltype(&DestroyIcon)> icon(raw, DestroyIcon);
    auto factory = MakeFactory();
    ComPtr<IWICBitmap> bitmap;
    Check(factory->CreateBitmapFromHICON(icon.get(), bitmap.GetAddressOf()));
    return CopyImage(factory.Get(), bitmap.Get());
}

Image ReadShellIcon(const fs::path& file) {
    if (!fs::is_regular_file(file)) throw Error{L"图标来源文件不存在或无法访问。"};
    SHFILEINFOW info{};
    // The image-list entry is the main icon. Asking the shell for an HICON directly adds the arrow.
    const auto list = reinterpret_cast<HIMAGELIST>(
        SHGetFileInfoW(file.c_str(), 0, &info, sizeof(info), SHGFI_SYSICONINDEX));
    return DecodeIconHandle(list ? ImageList_GetIcon(list, info.iIcon, ILD_TRANSPARENT) : nullptr);
}

void WriteNumber(std::vector<BYTE>& bytes, uint32_t number, unsigned count) {
    for (unsigned i = 0; i < count; ++i) bytes.push_back(static_cast<BYTE>(number >> (i * 8)));
}

std::vector<BYTE> EncodeFrame(const Image& image, int size, int percent) {
    Bitmap output(size, size, PixelFormat32bppARGB);
    const auto length = std::max(1L, std::lround(size * percent / 100.0));
    {
        Graphics graphics(&output);
        graphics.Clear(Color(0, 0, 0, 0));
        DrawImage(graphics, image, RectF(0, static_cast<float>(size - length),
                                        static_cast<float>(length), static_cast<float>(length)));
    }
    Rect rect(0, 0, size, size);
    BitmapData data{};
    if (output.LockBits(&rect, ImageLockModeRead, PixelFormat32bppARGB, &data) != Ok)
        throw Error{L"无法生成角标图像。"};

    const auto rowBytes = static_cast<size_t>(size) * 4;
    const auto maskStride = static_cast<size_t>((size + 31) / 32 * 4);
    std::vector<BYTE> bytes;
    bytes.reserve(40 + (rowBytes + maskStride) * size);
    WriteNumber(bytes, 40, 4);
    WriteNumber(bytes, size, 4);
    WriteNumber(bytes, size * 2, 4);
    WriteNumber(bytes, 1, 2);
    WriteNumber(bytes, 32, 2);
    WriteNumber(bytes, BI_RGB, 4);
    WriteNumber(bytes, static_cast<uint32_t>((rowBytes + maskStride) * size), 4);
    bytes.resize(40);
    const auto* start = static_cast<const BYTE*>(data.Scan0);
    for (int y = size - 1; y >= 0; --y) {
        const BYTE* row = start + y * data.Stride;
        bytes.insert(bytes.end(), row, row + rowBytes);
    }
    output.UnlockBits(&data);

    const size_t maskStart = bytes.size();
    bytes.resize(maskStart + maskStride * size);
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            if (bytes[40 + y * rowBytes + x * 4 + 3] == 0)
                bytes[maskStart + y * maskStride + x / 8] |= static_cast<BYTE>(0x80 >> (x % 8));
        }
    }
    return bytes;
}
}

bool IsIconSource(const fs::path& file) {
    const auto ext = Extension(file);
    return ext == L".lnk" || ext == L".url" || ext == L".exe";
}

Image ReadImage(const fs::path& file) {
    if (IsIconSource(file)) return ReadShellIcon(file);
    if (fs::file_size(file) > 64 * 1024 * 1024) throw Error{L"请选择小于 64 MB 的图片。"};
    auto factory = MakeFactory();
    ComPtr<IWICBitmapDecoder> decoder;
    const HRESULT result = factory->CreateDecoderFromFilename(file.c_str(), nullptr, GENERIC_READ,
                                                               WICDecodeMetadataCacheOnDemand, decoder.GetAddressOf());
    if (FAILED(result) && Extension(file) == L".webp")
        throw Error{L"无法读取 WebP。请安装 Windows WebP 图像扩展，或使用 PNG。"};
    Check(result);
    ComPtr<IWICBitmapFrameDecode> frame;
    Check(decoder->GetFrame(0, frame.GetAddressOf()));

    if (Extension(file) == L".ico") {
        UINT count = 0, width = 0, height = 0;
        Check(decoder->GetFrameCount(&count));
        Check(frame->GetSize(&width, &height));
        UINT bestArea = width * height;
        for (UINT i = 1; i < count; ++i) {
            ComPtr<IWICBitmapFrameDecode> candidate;
            if (SUCCEEDED(decoder->GetFrame(i, candidate.GetAddressOf())) &&
                SUCCEEDED(candidate->GetSize(&width, &height)) && width * height > bestArea) {
                bestArea = width * height;
                frame = std::move(candidate);
            }
        }
    }
    return CopyImage(factory.Get(), frame.Get());
}

Image ExtractIconImage(const fs::path& file, int index, int size) {
    HICON icon = nullptr;
    const UINT count = PrivateExtractIconsW(file.c_str(), index, size, size, &icon, nullptr, 1, 0);
    if (!count || count == UINT_MAX) {
        if (icon) DestroyIcon(icon);
        throw Error{L"无法读取当前角标。"};
    }
    return DecodeIconHandle(icon);
}

void DrawImage(Graphics& graphics, const Image& image, const RectF& area) {
    if (image.pixels.empty()) return;
    const float scale = std::min(area.Width / image.width, area.Height / image.height);
    const float width = image.width * scale, height = image.height * scale;
    const RectF fit(area.X + (area.Width - width) / 2, area.Y + (area.Height - height) / 2, width, height);
    Bitmap bitmap(image.width, image.height, image.width * 4, PixelFormat32bppARGB,
                  const_cast<BYTE*>(image.pixels.data()));
    ImageAttributes attributes;
    attributes.SetWrapMode(WrapModeTileFlipXY);
    graphics.SetInterpolationMode(InterpolationModeHighQualityBicubic);
    graphics.SetPixelOffsetMode(PixelOffsetModeHalf);
    const Status result = graphics.DrawImage(&bitmap, fit, 0.0f, 0.0f,
                                             static_cast<float>(image.width), static_cast<float>(image.height),
                                             UnitPixel, &attributes);
    if (result != Ok) throw Error{L"无法绘制角标。"};
}

std::vector<BYTE> EncodeIcon(const Image& image, int percent) {
    constexpr std::array sizes{16, 20, 24, 32, 40, 48, 64, 96, 128, 256};
    std::array<std::vector<BYTE>, sizes.size()> frames;
    percent = std::clamp(percent, 10, 100);
    std::vector<BYTE> bytes{0, 0, 1, 0};
    WriteNumber(bytes, static_cast<uint32_t>(sizes.size()), 2);
    auto offset = static_cast<uint32_t>(6 + 16 * sizes.size());
    for (size_t i = 0; i < sizes.size(); ++i) {
        frames[i] = EncodeFrame(image, sizes[i], percent);
        const auto dimension = static_cast<BYTE>(sizes[i] % 256);
        bytes.insert(bytes.end(), {dimension, dimension, 0, 0});
        WriteNumber(bytes, 1, 2);
        WriteNumber(bytes, 32, 2);
        const auto length = static_cast<uint32_t>(frames[i].size());
        WriteNumber(bytes, length, 4);
        WriteNumber(bytes, offset, 4);
        offset += length;
    }
    bytes.reserve(offset);
    for (const auto& frame : frames) bytes.insert(bytes.end(), frame.begin(), frame.end());
    return bytes;
}
}
