using System.Windows;

namespace ShortcutBadge;

internal static class Program
{
    [STAThread]
    private static int Main(string[] args)
    {
        if (args is ["--restore"] || args is ["--apply", _])
        {
            try
            {
                if (args.Length == 1)
                    BadgeSettings.Restore();
                else
                    BadgeSettings.Apply(args[1]);
                return 0;
            }
            catch (Exception ex)
            {
                MessageBox.Show(ex.Message, "快捷方式角标 · 操作失败", MessageBoxButton.OK, MessageBoxImage.Error);
                return 1;
            }
        }

        return new Application().Run(new MainWindow());
    }
}
