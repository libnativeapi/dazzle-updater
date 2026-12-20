// The example owns only its application window. UpdaterUI owns every update window,
// its controls, release notes, wording and dispatch in core/src/platform/windows/.
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Windows.Graphics;

namespace DazzleUpdater.WinUI3UpdaterUiExample;

internal sealed class HostWindow : Window
{
    internal HostWindow()
    {
        Title = Startup.HostApplicationName;
        SystemBackdrop = new MicaBackdrop();

        var panel = new StackPanel { Spacing = 12, Padding = new Thickness(20) };
        panel.Children.Add(new TextBlock { Text = Startup.HostApplicationName, FontSize = 20 });
        panel.Children.Add(new TextBlock
        {
            Text = Preview.Hint,
            TextWrapping = TextWrapping.Wrap,
        });

        var buttons = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 12 };
        var reset = new Button { Content = "Reset Demo" };
        reset.Click += (_, _) =>
        {
            Core.ResetDemo();
            Startup.Log("reset: UpdaterUI.ResetPreferences(); " + Core.Describe());
        };
        buttons.Children.Add(reset);
        var check = new Button { Content = "Check for Updates…" };
        check.Click += (_, _) =>
            Startup.Log($"check: UpdaterUI.CheckForUpdates() -> {Core.CheckForUpdates()}");
        buttons.Children.Add(check);
        panel.Children.Add(Preview.CreateMenu());
        panel.Children.Add(buttons);

        Content = panel;
        AppWindow.Resize(new SizeInt32(680, 440));
    }
}
