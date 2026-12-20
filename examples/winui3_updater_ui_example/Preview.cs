using System.Runtime.InteropServices;
using Microsoft.UI.Xaml.Controls;

namespace DazzleUpdater.WinUI3UpdaterUiExample;

internal static partial class Preview
{
    [LibraryImport("DazzleUpdater.Native", EntryPoint = "dazzle_demo_preview_text")]
    private static partial IntPtr Text(int index, int group);

    [LibraryImport("DazzleUpdater.Native", EntryPoint = "dazzle_demo_preview_show")]
    private static partial int Show(int index);

    internal static string? Hint => Marshal.PtrToStringUTF8(Text(-1, 1));

    internal static DropDownButton CreateMenu()
    {
        var menu = new MenuFlyout();
        MenuFlyoutSubItem? submenu = null;
        for (int i = 0; Marshal.PtrToStringUTF8(Text(i, 0)) is string title; ++i)
        {
            string? group = Marshal.PtrToStringUTF8(Text(i, 1));
            if (string.IsNullOrEmpty(group))
            {
                submenu = null;
            }
            else if (submenu?.Text != group)
            {
                submenu = new MenuFlyoutSubItem { Text = group };
                menu.Items.Add(submenu);
            }
            int index = i;
            var item = new MenuFlyoutItem { Text = title };
            item.Click += (_, _) => Startup.Log($"preview: {title} -> {Show(index)}");
            (submenu?.Items ?? menu.Items).Add(item);
        }
        return new DropDownButton { Content = Marshal.PtrToStringUTF8(Text(-1, 0)), Flyout = menu };
    }
}
