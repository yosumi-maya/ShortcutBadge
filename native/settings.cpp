#include "core.h"

#include <shlobj.h>
#include <shellapi.h>

#include <algorithm>
#include <cstring>
#include <optional>
#include <thread>
#include <chrono>

namespace badge {
namespace {
constexpr PCWSTR ShellKey = LR"(SOFTWARE\Microsoft\Windows\CurrentVersion\Explorer\Shell Icons)";
constexpr PCWSTR BackupKey = LR"(SOFTWARE\ShortcutBadgeStudio)";
constexpr PCWSTR ArrowValue = L"29";
constexpr PCWSTR OriginalValue = L"OriginalArrow";
constexpr PCWSTR BackupReady = L"BackupReady";

struct RegistryCloser {
    void operator()(HKEY key) const noexcept { RegCloseKey(key); }
};
using RegistryKey = std::unique_ptr<std::remove_pointer_t<HKEY>, RegistryCloser>;

struct Value {
    DWORD type;
    std::vector<BYTE> bytes;
};

void Check(LSTATUS code, PCWSTR message) {
    if (code != ERROR_SUCCESS) Fail(message, static_cast<DWORD>(code));
}

RegistryKey Open(HKEY root, PCWSTR name) {
    HKEY key = nullptr;
    const auto result = RegOpenKeyExW(root, name, 0, KEY_QUERY_VALUE | KEY_WOW64_64KEY, &key);
    if (result != ERROR_FILE_NOT_FOUND) Check(result, L"无法读取注册表。");
    return RegistryKey(key);
}

RegistryKey OpenWritable(HKEY root, PCWSTR name) {
    HKEY key = nullptr;
    Check(RegCreateKeyExW(root, name, 0, nullptr, REG_OPTION_NON_VOLATILE,
                          KEY_QUERY_VALUE | KEY_SET_VALUE | KEY_WOW64_64KEY, nullptr, &key, nullptr),
          L"无法写入角标设置，请允许管理员操作。");
    return RegistryKey(key);
}

std::optional<Value> ReadValue(HKEY key, PCWSTR name) {
    if (!key) return {};
    DWORD size = 0, type = 0;
    auto result = RegQueryValueExW(key, name, nullptr, &type, nullptr, &size);
    if (result == ERROR_FILE_NOT_FOUND) return {};
    Check(result, L"无法读取角标设置。");
    if (size > 1024 * 1024) throw Error{L"角标设置内容过长。"};
    Value value{type, std::vector<BYTE>(size)};
    Check(RegQueryValueExW(key, name, nullptr, &value.type, value.bytes.data(), &size),
          L"无法读取角标设置内容。");
    value.bytes.resize(size);
    return value;
}

void WriteValue(HKEY key, PCWSTR name, const std::optional<Value>& value) {
    if (value) {
        Check(RegSetValueExW(key, name, 0, value->type, value->bytes.data(), static_cast<DWORD>(value->bytes.size())),
              L"无法保存角标设置。");
    } else {
        const auto result = RegDeleteValueW(key, name);
        if (result != ERROR_FILE_NOT_FOUND) Check(result, L"无法删除角标设置。");
    }
}

bool HasBackup(HKEY key) {
    const auto value = ReadValue(key, BackupReady);
    return value && value->type == REG_DWORD && value->bytes == std::vector<BYTE>{1, 0, 0, 0};
}

std::wstring ValueText(const std::optional<Value>& entry) {
    if (!entry || (entry->type != REG_SZ && entry->type != REG_EXPAND_SZ) ||
        entry->bytes.size() % sizeof(wchar_t) != 0) return {};
    std::wstring value(entry->bytes.size() / sizeof(wchar_t), L'\0');
    if (!value.empty()) std::memcpy(value.data(), entry->bytes.data(), entry->bytes.size());
    const auto terminator = value.find(L'\0');
    if (terminator != value.npos) value.resize(terminator);
    if (entry->type == REG_EXPAND_SZ && !value.empty()) {
        const DWORD length = ExpandEnvironmentStringsW(value.c_str(), nullptr, 0);
        if (length) {
            std::wstring expanded(length, L'\0');
            const DWORD count = ExpandEnvironmentStringsW(value.c_str(), expanded.data(), length);
            if (count && count <= length) {
                expanded.resize(count - 1);
                return expanded;
            }
        }
    }
    return value;
}

State ParseState(const std::optional<Value>& value) {
    auto location = ValueText(value);
    int index = 0;
    const auto comma = location.rfind(L',');
    if (comma != location.npos) {
        wchar_t* end = nullptr;
        const wchar_t* suffix = location.c_str() + comma + 1;
        const long number = std::wcstol(suffix, &end, 10);
        if (end != suffix && *end == L'\0') {
            index = number;
            location.resize(comma);
        }
    }
    const auto first = location.find_first_not_of(L" \t\"");
    const auto last = location.find_last_not_of(L" \t\"");
    return {first == location.npos ? fs::path{} : fs::path(location.substr(first, last - first + 1)), index, false};
}

fs::path InstallFolder() {
    PWSTR folder = nullptr;
    const HRESULT result = SHGetKnownFolderPath(FOLDERID_ProgramFiles, 0, nullptr, &folder);
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> owned(folder, CoTaskMemFree);
    if (FAILED(result)) Fail(L"无法定位 Program Files。", static_cast<DWORD>(result));
    return fs::path(owned.get()) / L"ShortcutBadgeStudio";
}

std::wstring RandomName() {
    GUID guid{};
    const HRESULT result = CoCreateGuid(&guid);
    if (FAILED(result)) Fail(L"无法生成角标文件名。", static_cast<DWORD>(result));
    wchar_t name[40]{};
    StringFromGUID2(guid, name, ARRAYSIZE(name));
    std::wstring value;
    for (const wchar_t ch : std::wstring_view(name))
        if (iswxdigit(ch)) value += static_cast<wchar_t>(towlower(ch));
    return L"badge-" + value + L".ico";
}

bool SamePath(const fs::path& left, const fs::path& right) {
    return CompareStringOrdinal(left.c_str(), -1, right.c_str(), -1, TRUE) == CSTR_EQUAL;
}

void RemovePrevious(const std::optional<Value>& previous, const std::optional<Value>& original,
                    const fs::path& folder) {
    const auto file = ParseState(previous).file;
    const auto name = file.filename().wstring();
    if (SamePath(file.parent_path(), folder) && name.size() == 42 && name.starts_with(L"badge-") &&
        name.ends_with(L".ico") && std::all_of(name.begin() + 6, name.end() - 4, [](wchar_t ch) {
            return iswxdigit(ch) != 0;
        }) && !SamePath(file, ParseState(original).file)) {
        DeleteFileW(file.c_str());
    }
}

void WriteFileExclusive(const fs::path& path, std::span<const BYTE> bytes) {
    const HANDLE raw = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (raw == INVALID_HANDLE_VALUE) Fail(L"无法创建角标文件。", GetLastError());
    Handle file(raw);
    DWORD count = 0;
    if (!WriteFile(file.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr) ||
        count != bytes.size() || !FlushFileBuffers(file.get())) {
        const DWORD error = GetLastError();
        file.reset();
        DeleteFileW(path.c_str());
        Fail(L"无法保存角标文件。", error);
    }
}

std::vector<BYTE> ReadIconFile(const fs::path& source) {
    const HANDLE raw = CreateFileW(source.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (raw == INVALID_HANDLE_VALUE) Fail(L"无法打开生成的角标文件。", GetLastError());
    const Handle file(raw);
    LARGE_INTEGER length{};
    if (GetFileType(file.get()) != FILE_TYPE_DISK || !GetFileSizeEx(file.get(), &length) ||
        length.QuadPart < 22 || length.QuadPart > 1024 * 1024)
        throw Error{L"生成的角标文件大小无效。"};
    std::vector<BYTE> icon(static_cast<size_t>(length.QuadPart));
    DWORD count = 0;
    if (!ReadFile(file.get(), icon.data(), static_cast<DWORD>(icon.size()), &count, nullptr) || count != icon.size())
        Fail(L"无法读取生成的角标文件。", GetLastError());
    if (icon[0] || icon[1] || icon[2] != 1 || icon[3]) throw Error{L"生成的角标格式无效。"};
    return icon;
}
}

fs::path SystemFile(PCWSTR name) {
    wchar_t directory[MAX_PATH]{};
    const UINT length = GetSystemDirectoryW(directory, ARRAYSIZE(directory));
    if (!length || length >= ARRAYSIZE(directory)) Fail(L"无法定位 Windows 系统目录。", GetLastError());
    return fs::path(directory) / name;
}

State ReadSettings() {
    const auto shell = Open(HKEY_LOCAL_MACHINE, ShellKey);
    const auto backup = Open(HKEY_LOCAL_MACHINE, BackupKey);
    auto state = ParseState(ReadValue(shell.get(), ArrowValue));
    state.hasBackup = HasBackup(backup.get());
    return state;
}

void ChangeSettingsAt(HKEY root, PCWSTR shellKey, PCWSTR backupKey, const fs::path& folder,
                      bool restore, std::span<const BYTE> icon) {
    fs::create_directories(folder);
    const DWORD attributes = GetFileAttributesW(folder.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
        throw Error{L"无法使用角标保存目录。"};
    const HANDLE rawLock = CreateFileW((folder / L"changes.lock").c_str(), GENERIC_WRITE, 0, nullptr,
                                        OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (rawLock == INVALID_HANDLE_VALUE) Fail(L"无法锁定角标设置，请稍后重试。", GetLastError());
    const Handle lock(rawLock);
    const auto shell = OpenWritable(root, shellKey);
    const auto backup = OpenWritable(root, backupKey);
    const auto previous = ReadValue(shell.get(), ArrowValue);
    const bool ready = HasBackup(backup.get());
    const auto original = ready ? ReadValue(backup.get(), OriginalValue) : previous;

    if (restore) {
        if (!ready) return;
        WriteValue(shell.get(), ArrowValue, original);
        Check(RegFlushKey(shell.get()), L"无法保存还原结果。");
        WriteValue(backup.get(), BackupReady, {});
        WriteValue(backup.get(), OriginalValue, {});
        Check(RegFlushKey(backup.get()), L"无法清理还原记录。");
    } else {
        const fs::path path = folder / RandomName();
        WriteFileExclusive(path, icon);
        bool installed = false;
        try {
            if (!ready) {
                WriteValue(backup.get(), OriginalValue, previous);
                WriteValue(backup.get(), BackupReady, Value{REG_DWORD, {1, 0, 0, 0}});
                Check(RegFlushKey(backup.get()), L"无法备份原有角标。");
            }
            const std::wstring location = path.wstring() + L",0";
            const auto* first = reinterpret_cast<const BYTE*>(location.c_str());
            WriteValue(shell.get(), ArrowValue, Value{REG_SZ, {first, first + (location.size() + 1) * sizeof(wchar_t)}});
            installed = true;
            Check(RegFlushKey(shell.get()), L"无法保存新角标。");
        } catch (...) {
            if (!installed) DeleteFileW(path.c_str());
            throw;
        }
    }
    RemovePrevious(previous, original, folder);
}

void ChangeSettings(bool restore, const fs::path& source) {
    const auto icon = restore ? std::vector<BYTE>{} : ReadIconFile(source);
    ChangeSettingsAt(HKEY_LOCAL_MACHINE, ShellKey, BackupKey, InstallFolder(), restore, icon);
}

fs::path StageIcon(std::span<const BYTE> bytes) {
    const auto file = fs::temp_directory_path() / RandomName();
    WriteFileExclusive(file, bytes);
    return file;
}

void NotifyExplorer() {
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_FLUSHNOWAIT, nullptr, nullptr);
}

void RestartExplorer() {
    wchar_t windows[MAX_PATH]{};
    const UINT length = GetWindowsDirectoryW(windows, ARRAYSIZE(windows));
    if (!length || length >= ARRAYSIZE(windows)) Fail(L"无法定位资源管理器。", GetLastError());
    const auto explorer = fs::path(windows) / L"explorer.exe";

    if (const auto desktop = GetShellWindow()) {
        DWORD id = 0;
        GetWindowThreadProcessId(desktop, &id);
        const Handle shell(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE | SYNCHRONIZE, FALSE, id));
        if (!shell) Fail(L"无法打开资源管理器进程。", GetLastError());
        wchar_t executable[32768];
        DWORD count = ARRAYSIZE(executable);
        if (!QueryFullProcessImageNameW(shell.get(), 0, executable, &count) || !SamePath(fs::path(executable), explorer))
            throw Error{L"当前桌面未使用 Windows 资源管理器。"};
        if (!TerminateProcess(shell.get(), 0) || WaitForSingleObject(shell.get(), 8000) != WAIT_OBJECT_0)
            throw Error{L"资源管理器未能及时退出。"};
        std::this_thread::sleep_for(std::chrono::milliseconds(1200));
    }
    if (!GetShellWindow() &&
        reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", explorer.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) <= 32)
        throw Error{L"无法重新启动资源管理器。"};
    NotifyExplorer();
}
}
