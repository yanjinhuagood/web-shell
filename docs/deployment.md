# 托盘、发布与平台说明

## 系统托盘

`TrayIcon` 可创建托盘图标、工具提示和原生菜单。托盘图标与浏览器窗口是独立资源，因此关闭窗口后可以继续在托盘运行；用户应有明确的退出菜单。

```csharp
using var browser = new BrowserView(new BrowserOptions
{
    Title = "My app",
    EnableDefaultContextMenu = false
});
using var tray = new TrayIcon(new TrayOptions { ToolTip = "My app" });

var quit = new TrayMenuItem("退出");
quit.Click += (_, _) =>
{
    tray.Dispose();
    if (browser.IsOpen)
        browser.Close();
};

tray.SetMenu([quit]);
BrowserApplication.Run();
```

托盘功能支持 Windows、macOS 和 Linux，但 Linux 需要桌面环境提供 AppIndicator 运行时。`TrayIcon` 操作与菜单更新应在创建该对象的 UI 线程进行。托盘双击事件目前仅 Windows 支持。

TrayDemo 在 Windows 默认使用深色窗口和菜单，可从托盘的 Theme 子菜单切换 Light 和 Dark；关闭窗口后仍可切换托盘菜单。窗口主题会影响共用同一 WebView2 用户配置的其他 WebView。Windows 主题菜单在系统绘制后覆盖子菜单箭头，使其颜色与文字一致；系统菜单行为保持不变，但绘制效果可能因 Windows 版本和 DPI 而异。这些主题 API 仅支持 Windows；macOS 和 Linux 使用系统原生窗口和菜单。

更多菜单、勾选项和关闭窗口后留驻托盘的示例见 [TrayDemo](https://github.com/wivaryn/wivaryn/blob/main/samples/TrayDemo/Program.cs)。

## 编译与发布

### 常规构建

```powershell
dotnet build -c Release
```

`build` 是常规编译，不会生成单文件。

### NativeAOT 发布

模板和仓库示例已启用 NativeAOT。进入项目目录后执行：

```powershell
dotnet publish .\MyWivarynApp.csproj -c Release -o .\publish
```

在 Windows x64 上，发布目录应包含单个 `MyWivarynApp.exe`；双击即可启动。目标机仍需安装 Microsoft Edge WebView2 Runtime。

Linux/macOS 发布应针对目标 RID。应在相应目标平台发布，并确认已安装 .NET NativeAOT 所需本机编译工具链：

```bash
# Linux x64
dotnet publish ./MyWivarynApp.csproj -c Release -r linux-x64 -o ./publish
./publish/MyWivarynApp

# macOS Apple Silicon
dotnet publish ./MyWivarynApp.csproj -c Release -r osx-arm64 -o ./publish
./publish/MyWivarynApp
```

Linux ARM64 使用 `linux-arm64`，macOS Intel 使用 `osx-x64`。RID 必须与目标机器匹配；不能把某个架构生成的程序直接当作另一架构发布物。

## 目标机器运行依赖

| 平台 | 运行依赖与说明 |
|---|---|
| Windows x64 | 必须有 Microsoft Edge WebView2 Runtime；若目标机未安装，请从[微软 WebView2 下载页](https://developer.microsoft.com/microsoft-edge/webview2/)下载并安装 |
| macOS Apple Silicon / Intel | 系统 WKWebView；发布 RID 分别为 `osx-arm64` / `osx-x64` |
| Linux x64 / ARM64 | WebKitGTK 4.1；托盘功能还需要 AppIndicator。发行版的软件包名称可能不同 |

在 Ubuntu/Debian 系统上，运行时包通常分别为 `libwebkit2gtk-4.1-0` 和（使用托盘时）`libayatana-appindicator3-1`。开发构建还需要对应的开发包、CMake、C++ 编译器和 pkg-config。其他发行版请按包管理器查找 WebKitGTK 4.1 与 AppIndicator 运行时。

> 仓库当前的原生桥接 CI 会构建 Windows x64、Linux x64、macOS x64 和 macOS arm64 资产；目前只有 Windows x64 经过实际运行验证。跨平台分发前，请在目标系统和桌面环境中自行验证。

## 平台能力摘要

| 功能 | Windows | macOS | Linux |
|---|---:|---:|---:|
| 独立 `BrowserView` | 支持 | 支持 | 支持 |
| `LocalApplication` | 支持 | 不支持 | 不支持 |
| 系统托盘 | 支持 | 支持 | 支持（需 AppIndicator） |
| 托盘双击事件 | 支持 | 不支持 | 不支持 |
| 自定义标题栏 / 原生窗口管理 | 支持 | 不支持 | 不支持 |
| WebView 后端 | WebView2 | WKWebView | WebKitGTK 4.1 |

该表反映当前仓库代码中的能力约束，不代表所有组合均已在真实桌面环境验证。

## 常见问题排查

### Windows 提示 WebView2 Runtime 缺失

浏览器初始化失败时，Wivaryn 框架会显示系统提示框。请从[微软 WebView2 下载页](https://developer.microsoft.com/microsoft-edge/webview2/)下载并安装 Microsoft Edge WebView2 Runtime，然后重新启动应用。NativeAOT 不会把 WebView2 Runtime 一起打包进程序。

### macOS 无法创建 WKWebView

macOS 使用系统自带的 WKWebView，无需单独安装浏览器运行时。若系统 WebView 创建失败，Wivaryn 会尝试显示系统提示框；请检查 macOS 版本及系统组件状态。

### Linux 无法创建 WebView

确认系统安装了 WebKitGTK 4.1 运行时，并使用支持的 Linux x64 环境。Wivaryn 会尝试通过 `zenity` 或 `kdialog` 显示系统提示框；若两者均不可用，错误会写入标准错误输出。托盘初始化失败时，另外检查 AppIndicator 运行时和桌面 shell 支持情况。

### `PlatformNotSupportedException`

检查所调用的 API 是否有限定平台。例如 `LocalApplication` 当前只支持 Windows；自定义标题栏和窗口管理也要求独立 Windows 窗口。可先检查 `SupportsLocalApplications`、`SupportsWindowManagement` 等能力属性。

### `InvalidOperationException` 提示线程不正确

`BrowserView` 和 `TrayIcon` 都与创建它们的 UI 线程相关联。不要从后台线程直接访问窗口、导航或更新托盘菜单；通过 `InvokeAsync`、`PostMessage` 或 `SendMessageAsync` 将工作排入 UI 线程。

### NativeAOT 发布时报缺少本机工具

NativeAOT 发布需要本机平台对应的 C/C++ 工具链。先确认已安装目标 .NET SDK 和受支持的编译工具，再按错误信息补齐依赖。交叉编译不同操作系统通常不如在目标系统上发布可靠。
