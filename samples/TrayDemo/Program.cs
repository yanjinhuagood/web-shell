using Wivaryn;

internal static class Program
{
    [STAThread]
    private static int Main(string[] args)
    {
        try
        {
            bool darkTheme = true;
            using var browser = new BrowserView(new BrowserOptions
            {
                Title = "NativeAOT tray demo",
                EnableDeveloperTools = true,
                EnableDefaultContextMenu = true
            });
            browser.Error += (_, error) => throw new InvalidOperationException(error);
            if (OperatingSystem.IsWindows())
                browser.SetWindowTheme(darkTheme, darkTheme ? 0x1E1F1Du : 0xFFFFFFu);
            browser.NavigateToHtml("""
                <!doctype html>
                <html><head><meta charset="utf-8"><title>Tray demo</title>
                <style>
                  :root { color-scheme: light dark; }
                  @media (prefers-color-scheme: dark) {
                    body { background: #1e1f1d; color: #eee; }
                  }
                </style></head>
                <body>
                  <h1>NativeAOT tray demo</h1>
                  <p>Windows: press F12 or Ctrl+Shift+I, or right-click and select Inspect.</p>
                  <p>Linux: right-click and select Inspect Element if available.</p>
                  <p>macOS 13.3+: inspect this WebView from Safari's Develop menu.</p>
                  <p>On Windows, use the tray menu's Theme submenu to switch between Light and Dark.</p>
                  <p>Use the system tray icon to open the menu and interact with the application.</p>
                  <p>Closing this window leaves the tray running. Select Quit in the tray menu to exit.</p>
                </body></html>
                """);
            using var tray = new TrayIcon(new TrayOptions { ToolTip = "Independent NativeAOT tray" });
            if (OperatingSystem.IsWindows())
            {
                tray.SetMenuTheme(darkTheme);
                tray.DoubleClick += (_, _) => Console.WriteLine("Tray icon double-clicked.");
            }
            bool enabled = true;
            bool smokeTest = args.Contains("--smoke-test");
            bool quitSelected = false;
            void ChangeTheme(bool dark)
            {
                if (darkTheme == dark) return;
                if (browser.IsOpen)
                    browser.SetWindowTheme(dark, dark ? 0x1E1F1Du : 0xFFFFFFu);
                tray.SetMenuTheme(dark);
                darkTheme = dark;
                BuildMenu();
            }
            void BuildMenu()
            {
                var hello = new TrayMenuItem("Say hello");
                hello.Click += (_, _) => Console.WriteLine("Hello from a native tray menu.");
                var toggle = new TrayMenuItem("Enable notifications")
                {
                    IsCheckable = true,
                    IsChecked = enabled
                };
                toggle.Click += (_, _) =>
                {
                    enabled = !enabled;
                    Console.WriteLine($"Notifications enabled: {enabled}");
                    BuildMenu();
                };
                var quit = new TrayMenuItem("Quit");
                quit.Click += (_, _) =>
                {
                    quitSelected = true;
                    Console.WriteLine("tray-menu-ok");
                    tray.Dispose();
                    if (browser.IsOpen)
                        browser.Close();
                };
                List<TrayMenuItem> items = [
                    hello,
                    new TrayMenuItem("Options")
                    {
                        Items = [toggle, new TrayMenuItem("Unavailable") { IsEnabled = false }]
                    }
                ];
                if (OperatingSystem.IsWindows())
                {
                    var light = new TrayMenuItem("Light") { IsCheckable = true, IsChecked = !darkTheme };
                    var dark = new TrayMenuItem("Dark") { IsCheckable = true, IsChecked = darkTheme };
                    light.Click += (_, _) => ChangeTheme(false);
                    dark.Click += (_, _) => ChangeTheme(true);
                    items.Add(new TrayMenuItem("Theme") { Items = [light, dark] });
                }
                items.Add(TrayMenuItem.Separator());
                items.Add(quit);
                tray.SetMenu(items);
            }
            BuildMenu();
            tray.SetToolTip("NativeAOT tray: open the menu to quit");
            tray.SetIcon(null);
            Console.WriteLine($"Tray ready. PID: {Environment.ProcessId}");
            using var timeout = new CancellationTokenSource();
            if (smokeTest) timeout.CancelAfter(TimeSpan.FromSeconds(30));
            BrowserApplication.Run(timeout.Token);
            return smokeTest && !quitSelected ? 1 : 0;
        }
        catch (Exception exception)
        {
            Console.Error.WriteLine(exception);
            return 1;
        }
    }
}
