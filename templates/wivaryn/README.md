# Wivaryn 应用

这是一个使用 Wivaryn 在原生窗口中运行 Web 内容的 .NET 应用模板。

## 项目地址

- [GitHub](https://github.com/wivaryn/wivaryn)
- [AtomGit](https://atomgit.com/wivaryn/wivaryn)
- [Gitee](https://gitee.com/wivaryn/wivaryn)

## 运行

```powershell
dotnet run
```

## 发布单文件

在对应目标操作系统上执行命令。每条命令都会发布该 RID 的单个可执行文件。

```powershell
# Windows x64
dotnet publish .\WivarynDemo.csproj -c Release -r win-x64 -o .\publish\win-x64
```

```bash
# Linux x64
dotnet publish ./WivarynDemo.csproj -c Release -r linux-x64 -o ./publish/linux-x64

# Linux ARM64
dotnet publish ./WivarynDemo.csproj -c Release -r linux-arm64 -o ./publish/linux-arm64

# macOS Apple Silicon
dotnet publish ./WivarynDemo.csproj -c Release -r osx-arm64 -o ./publish/osx-arm64

# macOS Intel
dotnet publish ./WivarynDemo.csproj -c Release -r osx-x64 -o ./publish/osx-x64
```

Windows 目标机必须安装 Microsoft Edge WebView2 Runtime；macOS 使用系统自带的 WKWebView，无需额外安装；Linux 运行前需要安装 WebKitGTK 4.1。详情见[部署文档](https://wivaryn.github.io/wivaryn/deployment/)。

模板默认启用 `BrowserOptions.EnableDeveloperTools`。Windows 可按 F12 或 Ctrl+Shift+I；Linux 可尝试网页右键菜单中的“Inspect Element”，目前没有绑定快捷键；macOS 需要 13.3 或更高版本，可通过 Safari 的“开发”菜单检查应用 WebView。生产应用建议关闭开发者工具。更多信息见 [Wivaryn 文档](https://wivaryn.github.io/wivaryn/browser/#developer-tools)。


用户点击的 HTTP/HTTPS 链接默认交给系统默认浏览器。需要在当前 WebView 中打开时，可将 `BrowserOptions.OpenExternalLinksInBrowser` 设为 `false`。
