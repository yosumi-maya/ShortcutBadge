using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using Microsoft.Win32;

namespace ShortcutBadge;

internal static class BadgeSettings
{
    private const string ShellKey = @"SOFTWARE\Microsoft\Windows\CurrentVersion\Explorer\Shell Icons";
    private const string BackupKey = @"SOFTWARE\ShortcutBadgeStudio";
    private const string ArrowValue = "29";
    private const string OriginalValue = "OriginalArrow";
    private const string BackupReady = "BackupReady";
    private static string IconFolder => Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFiles), "ShortcutBadgeStudio");

    private static RegistryKey OpenMachine() => RegistryKey.OpenBaseKey(RegistryHive.LocalMachine,
        Environment.Is64BitOperatingSystem ? RegistryView.Registry64 : RegistryView.Registry32);

    internal static (string? Current, bool HasBackup) GetState()
    {
        using var machine = OpenMachine();
        using var shell = machine.OpenSubKey(ShellKey);
        using var backup = machine.OpenSubKey(BackupKey);
        return (shell?.GetValue(ArrowValue) as string, backup?.GetValue(BackupReady) is 1);
    }

    internal static void Apply(string source)
    {
        using var input = File.OpenRead(source);
        if (input.Length is < 22 or > 1024 * 1024)
            throw new InvalidDataException("生成的图标文件大小无效。");
        var bytes = new byte[(int)input.Length];
        input.ReadExactly(bytes);
        if (bytes[0] != 0 || bytes[1] != 0 || bytes[2] != 1 || bytes[3] != 0)
            throw new InvalidDataException("生成的图标格式无效。");

        using var operationLock = LockChanges();
        using var machine = OpenMachine();
        using var shell = machine.CreateSubKey(ShellKey);
        using var backup = machine.CreateSubKey(BackupKey);
        ApplyCore(shell, backup, bytes, IconFolder);
    }

    internal static void ApplyCore(RegistryKey shell, RegistryKey backup, byte[] bytes, string folder)
    {
        string icon = Path.Combine(folder, $"badge-{Guid.NewGuid():N}.ico");
        bool committed = false;
        try
        {
            using (var output = new FileStream(icon, FileMode.CreateNew, FileAccess.Write, FileShare.None))
            {
                output.Write(bytes);
                output.Flush(flushToDisk: true);
            }
            if (backup.GetValue(BackupReady) is not 1)
            {
                CopyValue(shell, ArrowValue, backup, OriginalValue);
                backup.SetValue(BackupReady, 1, RegistryValueKind.DWord);
                backup.Flush();
            }
            shell.SetValue(ArrowValue, $"{icon},0", RegistryValueKind.String);
            committed = true;
            shell.Flush();
        }
        finally
        {
            if (!committed)
                TryDelete(icon);
        }
        RemoveUnusedIcons(folder, icon);
    }

    internal static void Restore()
    {
        using var operationLock = LockChanges();
        using var machine = OpenMachine();
        using var shell = machine.CreateSubKey(ShellKey);
        using var backup = machine.CreateSubKey(BackupKey);
        RestoreCore(shell, backup, IconFolder);
    }

    internal static void RestoreCore(RegistryKey shell, RegistryKey backup, string folder)
    {
        if (backup.GetValue(BackupReady) is not 1)
            return;
        CopyValue(backup, OriginalValue, shell, ArrowValue);
        shell.Flush();
        backup.DeleteValue(BackupReady, throwOnMissingValue: false);
        backup.DeleteValue(OriginalValue, throwOnMissingValue: false);
        backup.Flush();
        RemoveUnusedIcons(folder, null);
    }

    private static FileStream LockChanges()
    {
        Directory.CreateDirectory(IconFolder);
        return new FileStream(Path.Combine(IconFolder, "changes.lock"), FileMode.OpenOrCreate, FileAccess.Write, FileShare.None);
    }

    private static void CopyValue(RegistryKey from, string fromName, RegistryKey to, string toName)
    {
        object? value = from.GetValue(fromName, null, RegistryValueOptions.DoNotExpandEnvironmentNames);
        if (value is null)
            to.DeleteValue(toName, throwOnMissingValue: false);
        else
            to.SetValue(toName, value, from.GetValueKind(fromName));
    }

    private static void RemoveUnusedIcons(string folder, string? keep)
    {
        foreach (string path in Directory.EnumerateFiles(folder, "badge-*.ico"))
        {
            if (Guid.TryParseExact(Path.GetFileNameWithoutExtension(path)[6..], "N", out _) &&
                !string.Equals(path, keep, StringComparison.OrdinalIgnoreCase))
                TryDelete(path);
        }
    }

    private static void TryDelete(string path)
    {
        try { File.Delete(path); }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }
    }
}

internal static class ExplorerRefresh
{
    internal static void Notify() => SHChangeNotify(0x08000000, 0x2000, 0, 0);

    internal static async Task Restart()
    {
        nint desktop = GetShellWindow();
        if (desktop != nint.Zero)
        {
            GetWindowThreadProcessId(desktop, out uint id);
            using var shell = Process.GetProcessById((int)id);
            if (!shell.ProcessName.Equals("explorer", StringComparison.OrdinalIgnoreCase))
                throw new InvalidOperationException("当前桌面未使用 Windows 资源管理器。");
            shell.Kill();
            await shell.WaitForExitAsync().WaitAsync(TimeSpan.FromSeconds(8));
            await Task.Delay(1200);
        }
        if (GetShellWindow() == nint.Zero)
            Process.Start(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.Windows), "explorer.exe"))?.Dispose();
        Notify();
    }

    [DllImport("shell32.dll")]
    private static extern void SHChangeNotify(uint evt, uint flags, nint first, nint second);
    [DllImport("user32.dll")]
    private static extern nint GetShellWindow();
    [DllImport("user32.dll")]
    private static extern uint GetWindowThreadProcessId(nint window, out uint processId);
}
