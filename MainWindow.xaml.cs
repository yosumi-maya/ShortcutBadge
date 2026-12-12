using System.ComponentModel;
using System.Diagnostics;
using System.IO;
using System.Windows;
using System.Windows.Media.Imaging;
using Microsoft.Win32;

namespace ShortcutBadge;

public partial class MainWindow : Window
{
    private static readonly string ShellLibrary = Path.Combine(Environment.SystemDirectory, "shell32.dll");
    // Estimate the medium desktop view: a 32-DIP overlay on a 48-DIP item.
    private const double MediumDesktopOverlayRatio = 32.0 / 48.0;
    private BitmapSource? selected;
    private bool busy;

    public MainWindow()
    {
        InitializeComponent();
        CurrentBase.Source = PreviewBase.Source = IconImages.Extract(ShellLibrary, 3, 96);
        double overlayWidth = CurrentCanvas.Width * MediumDesktopOverlayRatio;
        CurrentBadge.Width = CurrentBadge.Height = PreviewBadge.Width = PreviewBadge.Height = overlayWidth;
        UpdateCurrent();
    }

    private void ChooseFile(object sender, RoutedEventArgs e)
    {
        if (busy) return;
        var dialog = new OpenFileDialog { Filter = IconImages.Filter, CheckFileExists = true };
        if (dialog.ShowDialog(this) == true)
            LoadSource(dialog.FileName);
    }

    private void OnDragOver(object sender, DragEventArgs e)
    {
        e.Effects = !busy && e.Data.GetData(DataFormats.FileDrop) is string[] { Length: 1 }
            ? DragDropEffects.Copy : DragDropEffects.None;
        e.Handled = true;
    }

    private void OnDrop(object sender, DragEventArgs e)
    {
        if (!busy && e.Data.GetData(DataFormats.FileDrop) is string[] { Length: 1 } files)
            LoadSource(files[0]);
        e.Handled = true;
    }

    private void LoadSource(string path)
    {
        selected = null;
        PreviewBadge.Source = null;
        PreviewBase.Opacity = .45;
        ApplyButton.IsEnabled = false;
        SourceName.Text = Path.GetFileName(path);
        SourceName.ToolTip = path;
        try
        {
            selected = IconImages.Read(path);
            UpdatePreview();
            PreviewBase.Opacity = 1;
            ApplyButton.IsEnabled = true;
            Status.Text = Path.GetExtension(path).ToLowerInvariant() is ".lnk" or ".url" or ".exe"
                ? "已提取主图标。应用时 Windows 会请求管理员权限。"
                : "预览已就绪。应用时 Windows 会请求管理员权限。";
        }
        catch (Exception ex)
        {
            Status.Text = Path.GetExtension(path).Equals(".webp", StringComparison.OrdinalIgnoreCase)
                ? "无法读取 WebP。请安装 Windows WebP 图像扩展，或使用 PNG。"
                : $"无法导入文件。{ex.Message}";
        }
    }

    private void BadgeScaleChanged(object sender, RoutedPropertyChangedEventArgs<double> e) => UpdatePreview();

    private void UpdatePreview()
    {
        if (selected is not null)
            PreviewBadge.Source = IconImages.RenderBadge(selected, 96, (int)BadgeScale.Value);
    }

    private async void ApplyClicked(object sender, RoutedEventArgs e) => await Change(restore: false);
    private async void RestoreClicked(object sender, RoutedEventArgs e) => await Change(restore: true);

    private async Task Change(bool restore)
    {
        if (busy || (!restore && selected is null)) return;
        busy = true;
        ApplyButton.IsEnabled = RestoreButton.IsEnabled = RestartAfterChange.IsEnabled = BadgeScale.IsEnabled = false;
        Status.ToolTip = null;
        Status.Text = "等待管理员授权…";
        string? temporary = null;
        try
        {
            var command = new ProcessStartInfo
            {
                FileName = Environment.ProcessPath!,
                UseShellExecute = true,
                Verb = "runas"
            };
            if (restore)
                command.ArgumentList.Add("--restore");
            else
            {
                temporary = Path.Combine(Path.GetTempPath(), $"shortcut-badge-{Guid.NewGuid():N}.ico");
                using (var output = new FileStream(temporary, FileMode.CreateNew))
                    IconImages.WriteIco(output, selected!, (int)BadgeScale.Value);
                command.ArgumentList.Add("--apply");
                command.ArgumentList.Add(temporary);
            }

            using var worker = Process.Start(command) ?? throw new IOException("无法启动管理员操作。");
            await worker.WaitForExitAsync();
            if (worker.ExitCode != 0)
            {
                Status.Text = "操作失败，请查看管理员窗口中的错误信息。";
                UpdateCurrent(updateStatus: false);
                return;
            }

            UpdateCurrent(updateStatus: false);
            string result = restore ? "已恢复首次替换前的角标设置。" : "已保存新的角标设置。";
            ExplorerRefresh.Notify();
            if (RestartAfterChange.IsChecked == true)
            {
                Status.Text = $"{result} 正在重启资源管理器…";
                try
                {
                    await ExplorerRefresh.Restart();
                    Status.Text = $"{result} 若桌面尚未更新，请注销并重新登录。";
                }
                catch (Exception ex)
                {
                    Status.Text = $"{result} 资源管理器刷新失败，请注销并重新登录。";
                    Status.ToolTip = ex.Message;
                }
            }
            else
                Status.Text = $"{result} 若桌面尚未更新，请注销并重新登录。";
        }
        catch (Win32Exception ex) when (ex.NativeErrorCode == 1223)
        {
            Status.Text = "已取消管理员授权。";
        }
        catch (Exception ex)
        {
            Status.Text = $"操作失败。{ex.Message}";
        }
        finally
        {
            if (temporary is not null)
            {
                try { File.Delete(temporary); }
                catch (IOException) { }
                catch (UnauthorizedAccessException) { }
            }
            busy = false;
            ApplyButton.IsEnabled = selected is not null;
            RestartAfterChange.IsEnabled = BadgeScale.IsEnabled = true;
            UpdateCurrent(updateStatus: false);
        }
    }

    private void UpdateCurrent(bool updateStatus = true)
    {
        try
        {
            var (current, hasBackup) = BadgeSettings.GetState();
            RestoreButton.IsEnabled = hasBackup && !busy;
            if (current is null)
                CurrentBadge.Source = IconImages.Extract(ShellLibrary, -30, 96);
            else
            {
                int separator = current.LastIndexOf(',');
                int index = 0;
                bool hasIndex = separator >= 0 && int.TryParse(current.AsSpan(separator + 1), out index);
                string path = (hasIndex ? current[..separator] : current).Trim().Trim('"');
                CurrentBadge.Source = IconImages.Extract(path, hasIndex ? index : 0, 96);
            }

            if (updateStatus)
                Status.Text = hasBackup ? "已有替换记录，可以一键还原。" : "首次替换时会自动备份当前设置。";
        }
        catch (Exception ex)
        {
            CurrentBadge.Source = null;
            if (updateStatus)
                Status.Text = $"当前角标无法预览。{ex.Message}";
        }
    }
}
