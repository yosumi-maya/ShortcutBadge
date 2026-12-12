#pragma once

#include <windows.h>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace badge {
namespace fs = std::filesystem;

struct Error {
    std::wstring message;
};

[[noreturn]] inline void Fail(std::wstring message, DWORD code) {
    throw Error{std::move(message) + L"（" + std::to_wstring(code) + L"）"};
}

struct CloseHandleDeleter {
    void operator()(void* handle) const noexcept { CloseHandle(handle); }
};
using Handle = std::unique_ptr<void, CloseHandleDeleter>;

struct Image {
    int width = 0;
    int height = 0;
    std::vector<BYTE> pixels;
};

bool IsIconSource(const fs::path& file);
Image ReadImage(const fs::path& file);
Image ExtractIconImage(const fs::path& file, int index, int size);
std::vector<BYTE> EncodeIcon(const Image& image, int percent);
fs::path SystemFile(PCWSTR name);

struct State {
    fs::path file;
    int index = 0;
    bool hasBackup = false;
};

State ReadSettings();
void ChangeSettings(bool restore, const fs::path& source);
void ChangeSettingsAt(HKEY root, PCWSTR shellKey, PCWSTR backupKey, const fs::path& folder,
                      bool restore, std::span<const BYTE> icon);
fs::path StageIcon(std::span<const BYTE> bytes);
void NotifyExplorer();
void RestartExplorer();
}
