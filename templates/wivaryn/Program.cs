using Wivaryn;

internal static class Program
{
    [STAThread]
    private static int Main(string[] args)
    {
        var assembly = typeof(Program).Assembly;
        using var htmlStream = assembly.GetManifestResourceStream("WivarynDemo.IndexHtml")
            ?? throw new InvalidOperationException("The embedded wwwroot/index.html is missing.");
        using var reader = new StreamReader(htmlStream);
        string html = reader.ReadToEnd();
        using var logoStream = assembly.GetManifestResourceStream("WivarynDemo.Logo")
            ?? throw new InvalidOperationException("The embedded wwwroot/logo.png is missing.");
        using var logoBytes = new MemoryStream();
        logoStream.CopyTo(logoBytes);
        html = html.Replace("src=\"logo.png\"",
            $"src=\"data:image/png;base64,{Convert.ToBase64String(logoBytes.ToArray())}\"",
            StringComparison.Ordinal);

        string pagePath = Path.Combine(Path.GetTempPath(), $"Wivaryn-{Guid.NewGuid():N}.html");
        File.WriteAllText(pagePath, html, new System.Text.UTF8Encoding(false));
        try
        {
            using var browser = new BrowserView(new BrowserOptions
            {
                Title = "Wivaryn",
                EnableDeveloperTools = true,
                EnableDefaultContextMenu = false
            });
            using var timeout = new CancellationTokenSource();
            bool smoke = args.Contains("--smoke-test");
            bool passed = false;
            if (smoke)
            {
                timeout.CancelAfter(TimeSpan.FromSeconds(20));
                browser.NavigationCompleted += (_, _) => browser.ExecuteJavaScript("""
                    const logo = document.getElementById('logo');
                    if (!logo || !document.querySelector('h1')?.textContent.includes('Hello Wivaryn')) {
                        window.external.sendMessage('wivaryn-demo-failed');
                    } else {
                        logo.decode().then(
                            () => window.external.sendMessage('wivaryn-demo-ok'),
                            () => window.external.sendMessage('wivaryn-demo-failed'));
                    }
                    """);
                browser.MessageReceived += (_, message) =>
                {
                    passed = message == "wivaryn-demo-ok";
                    if (passed)
                        Console.WriteLine(message);
                    else
                        Console.Error.WriteLine(message);
                    browser.Close();
                };
            }
            browser.Navigate(new Uri(pagePath).AbsoluteUri);
            browser.Run(timeout.Token);
            return smoke && !passed ? 1 : 0;
        }
        finally
        {
            File.Delete(pagePath);
        }
    }
}
