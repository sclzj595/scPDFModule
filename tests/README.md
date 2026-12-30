# tests

## smoke_v3_m2.py

v3 编辑内核 M1/M2 回归冒烟（Windows，Python 3 标准库 + ctypes，无需安装第三方包）。
脚本会在 `%TEMP%\scpdf_测试语料` 下自动生成临时 PDF 语料，覆盖：

- `PdfView_*`：中文路径 Open、GetPageCount/GetPageInfo（`structSize` 校验）、`RenderPage` 尺寸上限、`FreeImage`、`FindText`、`SetEngine` 热切换、`OpenFromMemory`
- `PdfEdit_*`：Open/OpenFromMemory、GetPageInfo（MediaBox/CropBox/Rotate）、DeletePages/MovePage/InsertBlankPage/InsertPdf（含加密源密码错误）/ExtractPages、SetCropBox、SetPageRotation、BeginBatch/EndBatch 一步撤销、CancelBatch、Undo/Redo、SetMetadata、Save（`.bak` 备份 + 原子替换）、ExportBuffer、AES-256 加密与权限错误码
- 异常输入：不存在/损坏文件、越界页码、空句柄、`structSize` 不足等

### 用法

```powershell
# 默认测 build/qt65-mingw/bin
python tests\smoke_v3_m2.py

# 指定 DLL 目录（如 MSVC 构建）
python tests\smoke_v3_m2.py --bin build\qt65-msvc\bin

# 或通过环境变量 SCPDF_BIN_DIR 指定
$env:SCPDF_BIN_DIR = "F:\CODE\C++_code\PdfModule\build\qt65-msvc\bin"
python tests\smoke_v3_m2.py
```

### 门禁记录（2026-12-30）

- `qt65-mingw`：`cmake --build --preset qt65-mingw-build --clean-first` 通过；冒烟 **162 passed, 0 failed**
- `qt65-msvc`：`cmake --build --preset qt65-msvc-build --clean-first` 通过；冒烟 **162 passed, 0 failed**
