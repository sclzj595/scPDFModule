# HTML → PDF 导出（wkhtmltopdf 依赖治理）

> 对应实现：`src/export/Html2PdfExporter.{h,cpp}`、`src/api/PdfModuleCore.cpp`、`src/api/PdfModuleApi.cpp`
> 测试：`tests/smoke_html_export.py` + 假 wkhtmltopdf `tests/fake_wkhtmltopdf.cpp`

## 1. 结论

- 后端仍保留外部 `wkhtmltopdf`（不随 DLL 分发），不引入第二套渲染引擎；
- 依赖治理已落地：**确定性探测顺序**、**可诊断的错误信息**、**扩展参数**（显式 API + ini + 环境变量）、
  **每次调用独立临时目录并清理**、**先写临时输出并校验 `%PDF` 头再原子替换**；
- 替换/并行方案评估结论见 §7：保留 wkhtmltopdf，通过显式 `wkPath` 支持宿主自带定制版，接口留出后端替换空间。

## 2. 二进制探测顺序

优先级从高到低（找到即可执行文件即停）：

| 顺序 | 来源 | 说明 |
|---|---|---|
| 1 | `PdfExportOptions.wkPath`（`PdfModule_ExportHtmlToPdfEx` 显式参数） | 找不到直接失败，**不回退**后续来源 |
| 2 | 环境变量 `SCPDF_WKHTMLTOPDF` | 找不到直接失败 |
| 3 | `scChatPdf.ini` `[HtmlExport] wkPath=` | 找不到直接失败；ini 路径可用环境变量 `SCPDF_CONFIG_INI` 覆盖（便于测试/多实例） |
| 4 | 程序目录 | `<app>/wkhtmltopdf.exe`、`bin/`、`tools/`、`wkhtmltopdf/bin/` |
| 5 | 系统 `PATH` | `QStandardPaths::findExecutable` |

- 配置值为**路径**（含 `/` 或 `\`）时按绝对路径校验存在；为**裸文件名**时先在程序目录及其子目录查找，再查 `PATH`。
- 找不到时的错误信息：
  - 配置来源失败：`wkhtmltopdf 未找到：配置的路径无效（<路径>，来源：显式指定 / 环境变量 SCPDF_WKHTMLTOPDF / scChatPdf.ini [HtmlExport] wkPath）`；
  - 自动探测失败：`wkhtmltopdf 未找到（已搜索：<逐个候选>）。请安装 wkhtmltopdf（https://wkhtmltopdf.org/downloads.html），将可执行文件放到程序目录，或在 scChatPdf.ini 的 [HtmlExport] wkPath= 指定，或设置环境变量 SCPDF_WKHTMLTOPDF`。

## 3. 配置参数

### 3.1 v2 `PdfExportConf`（签名冻结，不变）

`pageSizeW/pageSizeH`（mm，必须 > 0）、`marginTop/Bottom/Left/RightMm`（负数按 0）、`jsDelayMs`（负数按 0，上限 600000）、`landscape`。
`conf = NULL` 时默认：A4 纵向 210×297mm、四边距 10mm、`jsDelayMs=0`。

### 3.2 扩展 `PdfExportOptions`（`PdfModule_ExportHtmlToPdfEx`，追加符号）

| 字段 | 语义 | 非法值 |
|---|---|---|
| `h.structSize` | 必须 `>= sizeof(PdfExportOptions)` | `-1` 并提示所需大小 |
| `h.version` | 必须 `== PDF_EDIT_API_VERSION(3)` | `-1` |
| `wkPath` | 见 §2 | 配置了但找不到 → `-1` |
| `timeoutMs` | `0` 自动（`3000 + jsDelayMs + 7000`）；`>=1000` 显式超时 | 其余（含负值）→ `-1` |
| `dpi` | `0` 不传；`1~4800` → `--dpi` | 其余 → `-1` |
| `zoom` | `0` 不传；`(0, 10]` → `--zoom` | 其余 → `-1` |
| `flags` | bit0 `PDF_EXPORT_OPT_DISABLE_SMART_SHRINKING` → `--disable-smart-shrinking` | 其它位 → `-1` |
| `extraArgs` | 追加参数，`QProcess::splitCommand` 解析（支持引号），放在标准参数之后、输入/输出路径之前 | — |

`opt = NULL` 等价 v2 行为（仍读取环境变量与 ini 配置）。
标准参数顺序：`--page-size`、四边距、可选 `--orientation Landscape`、`--javascript-delay`、可选 `--dpi`/`--zoom`/`--disable-smart-shrinking`、`extraArgs`、`<临时 html>`、`<临时输出 pdf>`。

### 3.3 `scChatPdf.ini` `[HtmlExport]`（可选段）

```ini
[HtmlExport]
; wkPath=C:/Program Files/wkhtmltopdf/bin/wkhtmltopdf.exe
; timeoutMs=0      ; 0=自动；>=1000 显式
; dpi=96
; zoom=1.0
; disableSmartShrinking=0
; extraArgs=--disable-local-file-access
```

- 手写解析该段（不经 `QSettings` 转义），Windows 路径可直接写单反斜杠；带空格路径可加双引号（引号内 `\\` 会还原为 `\`）。
- 非法数值（`timeoutMs` 非 0 且 <1000、`dpi` 越界、`zoom` 越界）按未配置忽略，不阻断导出。
- 读写优先级：显式 `PdfExportOptions` > `[HtmlExport]`；`wkPath` 另加环境变量一层（见 §2）。

## 4. 错误诊断

| 场景 | 返回 | `errMsg` 关键内容 |
|---|---|---|
| 参数/句柄非法 | `-1` | `句柄为空` / `html 为空` / `outPath 为空` / `输出路径为空` / `页面尺寸非法` / `输出目录不存在` / `timeoutMs 非法` / `dpi 非法` / `zoom 非法` / `opt 结构体大小不足` / `opt.version 非法` / `opt.flags 含未知位` |
| 二进制未找到 / 配置路径无效 | `-1` | `wkhtmltopdf 未找到` + 已搜索位置或配置来源 + 安装引导 |
| 启动失败 | `-1` | `wkhtmltopdf 启动失败（<bin>）：<QProcess errorString>` |
| 超时 | `-1` | `wkhtmltopdf 渲染超时（等待 <ms> ms，jsDelay=<ms> ms，程序：<bin>）`，子进程 `kill()` 并回收 |
| 非零退出/崩溃 | `-1` | `wkhtmltopdf 执行失败（exitCode=<n>，退出状态=正常退出/崩溃，程序：<bin>）：<stderr 单行截断>` |
| 未生成输出 / 输出非 PDF | `-1` | `wkhtmltopdf 未生成有效 PDF（输出为空或缺失）` / `缺少 %PDF 文件头` |
| 覆盖/写入失败 | `-1` | `无法替换已有输出文件` / `无法写入输出文件`（已有旧文件回滚保留） |

错误缓冲为 UTF-8，写入时按字节截断且不会截断在多字节字符中间；`errMsg=NULL` 或 `errBufLen<=0` 安全忽略。

## 5. 临时文件与输出替换

- 每次调用创建独立 `QTemporaryDir(<temp>/scpdf_html_XXXXXX)`，写入 UTF-8 `page.html`，返回前（含所有失败/超时路径）删除；
- 输出先写目标目录下隐藏临时文件 `.<name>.scpdf-tmp-<uuid>.pdf`，退出码 0 后校验存在、非空、含 `%PDF` 头；
- 目标已存在时先改名为 `.<name>.scpdf-bak-<uuid>` 再换入新文件，换入失败回滚旧文件，成功删除备份；
- 失败/超时不会破坏已有 `outPath`，也不会在输出目录残留临时文件（`tests/smoke_html_export.py` 覆盖）。

## 6. 日志

- `SCPDF_LOGI("html", ...)`：解析到的二进制与来源、导出成功（bin/out/bytes/timeout/jsDelay）；
- `SCPDF_LOGW("html", ...)`：所有失败诊断信息；
- 仅在 `SC_PDF_ENABLE_LOGGER=ON` 时编入。

## 7. 替换 / 并行方案评估

| 方案 | 优点 | 缺点 / 风险 | 结论 |
|---|---|---|---|
| 保留外部 `wkhtmltopdf`（现状） | 对 ECharts 等 JS 报表渲染成熟；DLL 体积不膨胀；授权友好 | 需宿主安装/随宿主分发；Qt WebKit 内核老旧 | **保留为唯一后端**，治理探测/配置/诊断/临时文件 |
| 嵌入 Qt WebEngine 打印 | Qt 官方接口、无需外部进程 | 体积 +100MB 级、需部署 Chromium 资源、沙箱/权限问题、许可证审查 | 不采用（对桌面 IM 宿主代价过高） |
| 无头 Chromium / 复用 Electron | 排版最现代、宿主已有 Electron 时可用 | Qt 宿主需额外分发 Chromium；启动慢、内存高；Qt 侧需另起 RPC | 不内置；Electron 宿主可自行用 Chromium 打印，不走本 DLL |
| `QTextDocument` 打印 | Qt 内置、零外部依赖、矢量文字 | 不支持 JS/CSS3/复杂布局，ECharts 无法渲染 | 仅可作降级备选，不作为默认（会破坏现有报表语义） |
| 系统浏览器打印为 PDF | 零额外分发 | 需用户交互/驱动不稳定，无生产可靠性 | 不采用 |

后续如要替换后端：保持 `PdfModule_ExportHtmlToPdf`/`Ex` 签名不变，在 `Html2PdfExporter` 内按配置选择后端实现即可；
当前通过 `wkPath`/`extraArgs` 已支持宿主自带定制版（如 patched-Qt 的 wkhtmltopdf）并行部署多个版本。

## 8. 测试与门禁

```powershell
# 先构建假 wkhtmltopdf（-DSC_PDF_BUILD_TESTS=ON）与目标 DLL
python tests/smoke_html_export.py --bin build/qt65-msvc/bin --fake-wk build/qt65-msvc/testbin/fake_wkhtmltopdf.exe
```

脚本覆盖：未找到/配置无效/短缓冲/NULL 缓冲；正常导出参数与 UTF-8、临时目录清理、输出替换且无残留；
非零退出码/无输出/非 PDF/启动失败且保留旧输出；conf 合法性、NULL conf 默认值、NULL 句柄/指针；
Ex 选项（wkPath 优先级、dpi/zoom/disableSmartShrinking/extraArgs 引号分组、各非法值诊断、NULL opt）；
ini（读值/优先级/非法值忽略/路径无效）；显式超时 1s 内终止慢渲染子进程且无残留、自动时限覆盖 jsDelayMs。
