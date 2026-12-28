# PdfModule 第三方依赖（3rdparty）

更新时间：2026-12-23

目标：给 PdfModule 的 MinGW 预设（Qt 6.5.3 mingw_64 + GCC 11.2 / Qt 5.15.2 mingw81_64 + GCC 8.1，msvcrt）和 MSVC 预设（Qt 6.5.3 msvc2019_64 / Qt 5.15.2 msvc2019_64，VS2019 14.29）以及后续 scChat 内置 PDF 预览（`G:\GitLocal\sc-chat2`）准备双引擎依赖（MuPDF + Poppler）。

## 先看结论

- **Poppler 用 24.03.0，不用 26.12.0。** poppler 从 24.04 起要求 C++20，25.12 起要求 C++23（`CMAKE_CXX_STANDARD 23`）；24.03.0 是最后一个 C++17 版本（CMake ≥ 3.16、Freetype ≥ 2.10、Qt6 ≥ 6.2，Windows 默认 `FONT_CONFIGURATION=win32`，不需要 fontconfig）。26.12.0 源码已挪到 `_doubao_cleanup/poppler-26.12.0_cxx23_unused.tar.xz`。
- 已用 **GCC 11.2 + Qt 6.5.3**（`F:\Apps\QT\Tools\mingw1120_64` + `F:\Apps\QT\6.5.3\mingw_64`）在临时目录实测：configure 通过 → 149/149 编译链接通过 → 产出 `libpoppler-135.dll` + `libpoppler-qt6-3.dll`，产物已按安装前缀布局放进 `3rdparty/poppler/qt65-mingw/`，可直接给 PdfModule 的 MinGW 预设用。
- **Qt 5.15.2 的 poppler-qt5 也编好了**：用 Qt 5.15.2 自带的 `mingw81_64` kit + `F:\Apps\Qt5.15.2\Tools\mingw810_64`（GCC 8.1）对同一份 24.03.0 源码 `-DENABLE_QT5=ON -DENABLE_QT6=OFF`，149/149 通过，产出 `libpoppler-qt5-1.dll` + `libpoppler-qt5.dll.a`，放 `3rdparty/poppler/qt515-mingw/`。
- **MSVC 2019（14.29，x64）这一路也齐了**：VS2019 装在 `E:\IDE_FOR_ALL\visual studio 2019 professional`（非标准路径，注册表里没有，vswhere 查不到），构建走 `vcvars64.bat` + Ninja + `cl`（不用 VS 生成器，也不改注册表）。产出：`3rdparty/mupdf/msvc2019_64/`（MuPDF，一份，两个 Qt 版本共用）、`3rdparty/poppler/qt65-msvc/`（MSVC + Qt 6.5.3）、`3rdparty/poppler/qt515-msvc/`（MSVC + Qt 5.15.2），以及编译期用的 `3rdparty/poppler/deps-msvc/`。

## 目录结构

```
3rdparty/
├─ SHA256SUMS.txt                       下载文件与产物的 SHA256 清单
├─ mupdf/
│  ├─ mingw64/                          解压好的 MuPDF 1.28.2（MSYS2 mingw64 包，C API）
│  │  ├─ bin/                           libmupdf.dll + 运行时真正需要的 17 个 DLL（已按导入表收敛，共 18 个）
│  │  ├─ include/mupdf/…                头文件，入口 mupdf/fitz.h
│  │  └─ lib/libmupdf.dll.a             MinGW 导入库
│  └─ msvc2019_64/                      MuPDF 的 MSVC 版前缀（同一份纯 C DLL，只是补了 MSVC 导入库）
│     ├─ bin/                           libmupdf.dll + 17 个依赖 DLL（与 mingw64\bin 相同）
│     ├─ include/mupdf/…                同 mingw64\include
│     └─ lib/mupdf.lib                  dumpbin /exports + lib /def 生成的导入库（1.0 MB）
└─ poppler/
   ├─ poppler-24.03.0.tar.xz            Poppler 源码（最后一个 C++17 版本）
   ├─ poppler-24.03.0/                  解压出来的源码（各构建命令的 -S 目录）
   ├─ poppler-data-0.4.12.tar.gz        中文 CMap 等运行期数据
   ├─ deps/                             MinGW 编译用的纯 C 依赖前缀（从 MSYS2 包解出，原始包在 `_doubao_cleanup/mupdf_packages`）
   │  ├─ include/                       freetype2/、zlib.h、zconf.h、jpeglib.h…、openjpeg-2.5/
   │  ├─ lib/                           libfreetype/libjpeg/libopenjp2/libz 的 .dll.a + cmake/
   │  └─ bin/                           zlib/freetype/jpeg/openjpeg 的 dll + 工具 exe（cmake config 会校验这些文件存在）
   ├─ deps-msvc/                        MSVC 编译用的 C 依赖前缀（头/DLL 同 deps，lib 换成 .lib）
   │  ├─ include/                       同 deps/include，仅 zconf.h 注释掉了 HAVE_UNISTD_H（MSVC 无 unistd.h）
   │  ├─ lib/                           freetype.lib zlib.lib jpeg.lib openjp2.lib + cmake/openjpeg-2.5（手写最小 config）
   │  └─ bin/                           libfreetype-6.dll libjpeg-8.dll libopenjp2-7.dll libz-1.dll
   ├─ qt515-mingw/                      GCC 8.1（Qt5.15.2 mingw81_64）编出的 poppler-qt5
   │  ├─ bin/     libpoppler-135.dll  libpoppler-qt5-1.dll  libz-1.dll
   │  ├─ lib/     libpoppler.dll.a    libpoppler-qt5.dll.a
   │  └─ include/poppler/qt5/*.h        官方头 poppler-qt5.h 等 + 生成的 poppler-export.h / poppler-version.h
   ├─ qt515-msvc/                       MSVC 2019 + Qt 5.15.2 msvc2019_64 编出的 poppler-qt5
   │  ├─ bin/     poppler.dll  poppler-qt5.dll  libz-1.dll
   │  ├─ lib/     poppler.lib  poppler-qt5.lib
   │  └─ include/poppler/qt5/*.h
   ├─ qt65-mingw/                       GCC 11.2 + Qt 6.5.3 编出的 poppler-qt6（已按前缀布局放好）
   │  ├─ bin/     libpoppler-135.dll  libpoppler-qt6-3.dll  libz-1.dll
   │  ├─ lib/     libpoppler.dll.a    libpoppler-qt6.dll.a
   │  └─ include/poppler/qt6/*.h
   └─ qt65-msvc/                        MSVC 2019 + Qt 6.5.3 msvc2019_64 编出的 poppler-qt6
      ├─ bin/     poppler.dll  poppler-qt6.dll  libz-1.dll
      ├─ lib/     poppler.lib  poppler-qt6.lib
      └─ include/poppler/qt6/*.h
```

## 下载来源

| 组件 | 版本 | 来源 URL |
|---|---|---|
| MuPDF（MinGW DLL/头/导入库） | 1.28.2-1（MSYS2，2026-08-24） | `https://mirror.msys2.org/mingw/mingw64/mingw-w64-x86_64-libmupdf-1.28.2-1-any.pkg.tar.zst` |
| MuPDF 运行时依赖包 | 原始 MSYS2 包已挪到 `_doubao_cleanup/mupdf_packages/` | `https://mirror.msys2.org/mingw/mingw64/<包文件名>`（libstdc++ 的 URL 写作 `mingw-w64-x86_64-libstdc%2B%2B-16.2.0-7-any.pkg.tar.zst`） |
| Poppler 源码 | 24.03.0（2024-03-03） | `https://poppler.freedesktop.org/poppler-24.03.0.tar.xz` |
| poppler-data | 0.4.12 | `https://poppler.freedesktop.org/poppler-data-0.4.12.tar.gz` |

说明：

- muPDF 官网（mupdf.com/releases）只发源码，没有官方 Windows 二进制；这里用的是 MSYS2 mingw64 仓库的 `libmupdf` 包（纯 C 的 `libmupdf.dll`，不依赖 libstdc++；`libmupdfcpp.dll` 等用不到的 DLL 已挪到 `_doubao_cleanup/`）。
- Poppler 没有“配 Qt 6.5.3 的现成包”。MSYS2 的 `mingw-w64-x86_64-poppler-qt6-26.12.0-1` 链接的是 MSYS2 的 Qt 6.12.1，它的 `libpoppler-qt6-3.dll` 从 Qt6Core/Qt6Gui 导入的符号里有 9 个在官方 Qt 6.5.3 里没有（如 `qt_version_tag_6_12`、`QString::toStdString` 等），**不能用**。所以 poppler-qt6 只能用 Qt 6.5.3 mingw_64 + GCC 11.2 自编。
- `deps/` 的 4 个 C 库来自 MSYS2 包（原始包在 `_doubao_cleanup/mupdf_packages/`）：freetype-2.15.0-1、zlib-1.4-3、libjpeg-turbo-3.2.2-1、openjpeg2-2.5.4-2。其中 freetype 没有 CMake config（只有 pkgconfig，且 prefix 写死 `/mingw64`），configure 时要显式给 `FREETYPE_*` 三个变量；zlib / libjpeg-turbo / openjpeg2 自带 CMake config，靠 `CMAKE_PREFIX_PATH` 找到。

## 复现构建（产物已就位，这一步可选）

在项目根目录 `F:\CODE\C++_code\PdfModule`，PowerShell：

```powershell
$dep = "F:/CODE/C++_code/PdfModule/3rdparty/poppler/deps"
$env:Path = "F:\Apps\QT\Tools\mingw1120_64\bin;F:\Apps\QT\Tools\Ninja;F:\Apps\QT\6.5.3\mingw_64\bin;" + $env:Path

cmake -S 3rdparty/poppler/poppler-24.03.0 -B build/poppler-mingw -G Ninja `
  -DCMAKE_BUILD_TYPE=Release `
  -DCMAKE_C_COMPILER=F:/Apps/QT/Tools/mingw1120_64/bin/gcc.exe `
  -DCMAKE_CXX_COMPILER=F:/Apps/QT/Tools/mingw1120_64/bin/g++.exe `
  -DCMAKE_PREFIX_PATH="F:/Apps/QT/6.5.3/mingw_64;$dep" `
  -DFREETYPE_INCLUDE_DIR_ft2build=$dep/include/freetype2 `
  -DFREETYPE_INCLUDE_DIR_freetype2=$dep/include/freetype2 `
  -DFREETYPE_LIBRARY=$dep/lib/libfreetype.dll.a `
  -DENABLE_QT6=ON -DBUILD_QT6_TESTS=OFF `
  -DENABLE_QT5=OFF -DBUILD_QT5_TESTS=OFF `
  -DENABLE_CPP=OFF -DBUILD_CPP_TESTS=OFF `
  -DENABLE_GLIB=OFF -DBUILD_GTK_TESTS=OFF -DENABLE_GOBJECT_INTROSPECTION=OFF -DENABLE_GTK_DOC=OFF `
  -DENABLE_UTILS=OFF -DBUILD_MANUAL_TESTS=OFF `
  -DENABLE_BOOST=OFF -DENABLE_LCMS=OFF -DENABLE_LIBTIFF=OFF -DENABLE_LIBCURL=OFF `
  -DENABLE_NSS3=OFF -DENABLE_GPGME=OFF -DENABLE_ZLIB_UNCOMPRESS=OFF

cmake --build build/poppler-mingw        # 149 个目标，几分钟
```

各开关含义：默认开但本机没有/不需要的全关（Boost 缺了会 FATAL 提示用 `ENABLE_BOOST=OFF`；LCMS2、libtiff、libcurl、nss3、gpgme、glib、cpp wrapper、命令行工具、测试同理）。`ENABLE_DCTDECODER` 默认 `libjpeg`、`ENABLE_LIBOPENJPEG` 默认 `openjpeg2`，deps 里都提供了，保留默认即可（PDF 里的 JPEG / JPEG2000 图像能解）。

构建完要收集的产物（当前 `qt65-mingw/` 就是这么来的）：

| 来源 | 放到 |
|---|---|
| `build/poppler-mingw/libpoppler-135.dll`、`build/poppler-mingw/qt6/src/libpoppler-qt6-3.dll` | `bin/` |
| `3rdparty/poppler/deps/bin/libz-1.dll` | `bin/` |
| `build/poppler-mingw/libpoppler.dll.a`、`build/poppler-mingw/qt6/src/libpoppler-qt6.dll.a` | `lib/` |
| `3rdparty/poppler/poppler-24.03.0/qt6/src/*.h` + `build/poppler-mingw/qt6/src/poppler-export.h`、`poppler-version.h` | `include/poppler/qt6/` |

### Qt 5.15.2 mingw81_64 → poppler-qt5（`qt515-mingw/`）

同一份 `poppler-24.03.0` 源码，换工具链：`F:\Apps\Qt5.15.2\5.15.2\mingw81_64`（Qt 5.15.2 自带 kit）+ `F:\Apps\Qt5.15.2\Tools\mingw810_64`（g++ 8.1.0，x86_64-posix-seh）。

```powershell
$dep = "F:/CODE/C++_code/PdfModule/3rdparty/poppler/deps"
$env:Path = "F:\Apps\Qt5.15.2\Tools\mingw810_64\bin;F:\Apps\QT\Tools\Ninja;F:\Apps\Qt5.15.2\5.15.2\mingw81_64\bin;" + $env:Path
cmake -S 3rdparty/poppler/poppler-24.03.0 -B build/poppler-qt515-mingw -G Ninja `
  -DCMAKE_BUILD_TYPE=Release `
  -DCMAKE_C_COMPILER=F:/Apps/Qt5.15.2/Tools/mingw810_64/bin/gcc.exe `
  -DCMAKE_CXX_COMPILER=F:/Apps/Qt5.15.2/Tools/mingw810_64/bin/g++.exe `
  -DCMAKE_PREFIX_PATH="F:/Apps/Qt5.15.2/5.15.2/mingw81_64;$dep" `
  -DFREETYPE_INCLUDE_DIR_ft2build=$dep/include/freetype2 `
  -DFREETYPE_INCLUDE_DIR_freetype2=$dep/include/freetype2 `
  -DFREETYPE_LIBRARY=$dep/lib/libfreetype.dll.a `
  -DENABLE_QT5=ON -DBUILD_QT5_TESTS=OFF -DENABLE_QT6=OFF -DBUILD_QT6_TESTS=OFF `
  -DENABLE_CPP=OFF -DBUILD_CPP_TESTS=OFF -DENABLE_GLIB=OFF -DBUILD_GTK_TESTS=OFF `
  -DENABLE_GOBJECT_INTROSPECTION=OFF -DENABLE_GTK_DOC=OFF -DENABLE_UTILS=OFF -DBUILD_MANUAL_TESTS=OFF `
  -DENABLE_BOOST=OFF -DENABLE_LCMS=OFF -DENABLE_LIBTIFF=OFF -DENABLE_LIBCURL=OFF `
  -DENABLE_NSS3=OFF -DENABLE_GPGME=OFF -DENABLE_ZLIB_UNCOMPRESS=OFF
cmake --build build/poppler-qt515-mingw
```

- Qt5 绑定除了 Qt5Core/Qt5Gui 还要 `Qt5Xml`、`Qt5Widgets`、`Qt5Test` 的 cmake config（mingw81_64 都自带，缺一个 configure 就报）。
- 产物：`libpoppler-135.dll`（3.83 MB，与 qt6 那份是分别编的，大小略有差异）、`qt5/src/libpoppler-qt5-1.dll`（0.95 MB）、`libpoppler.dll.a`、`qt5/src/libpoppler-qt5.dll.a`；头 = `poppler-24.03.0/qt5/src/*.h` + `build/poppler-qt515-mingw/qt5/src/poppler-export.h`、`poppler-version.h`。已按 `qt515-mingw/{bin,lib,include/poppler/qt5}` 放好。
- `qt515-mingw/bin` 的 DLL 运行时还需要 `mupdf\mingw64\bin` 里的 `libfreetype-6.dll`、`libjpeg-8.dll`、`libopenjp2-7.dll`，以及 Qt 5.15.2 的 `Qt5Core.dll / Qt5Gui.dll / Qt5Xml.dll`（`mingw81_64\bin`）。

### MSVC 2019（14.29）→ MuPDF / poppler-qt6 / poppler-qt5

环境：`vcvars64.bat`（`E:\IDE_FOR_ALL\visual studio 2019 professional\VC\Auxiliary\Build\vcvars64.bat`）+ Ninja + `cl`（19.29.30158）；CMake 用 `F:\Apps\QT\Tools\CMake_64\bin\cmake.exe`（3.29.3）。**不要用 `-G "Visual Studio 16 2019"`**：VS 装在非标准路径且注册表里没有记录，生成器找不到它，只能走 vcvars64 + Ninja。

**MuPDF（不重编源码）**：`libmupdf.dll` 是纯 C ABI（依赖表里只有 msvcrt + 一批 C 库，没有 libstdc++/libgcc），MSVC 可以直接链。做法：`dumpbin /exports libmupdf.dll` 抓出 4229 个导出 → 写成 `mupdf.def` → `lib /machine:x64 /def:mupdf.def /out:mupdf.lib`，再把 DLL/头/导入库按 `3rdparty/mupdf/msvc2019_64/{bin,include,lib}` 放好。

**deps-msvc**：头文件和 DLL 复用 `deps/`，4 个 `.lib` 同样由 DLL 导出生成：`libfreetype-6.dll→freetype.lib`、`libz-1.dll→zlib.lib`、`libjpeg-8.dll→jpeg.lib`、`libopenjp2-7.dll→openjp2.lib`。只有两处为 MSVC 做了调整（只改 `deps-msvc` 这份拷贝）：
- `include/zconf.h`：注释掉 `#define HAVE_UNISTD_H 1`，否则它 `#include <unistd.h>`，MSVC 报 C1083。
- `lib/cmake/openjpeg-2.5/OpenJPEGConfig.cmake`：手写的最小 config，定义 `openjp2` 导入目标并指向 `openjp2.lib` / `libopenjp2-7.dll`（原版 targets 文件指向 MinGW 的 `.dll.a`，MSVC 用不了）。

**poppler-qt6 / poppler-qt5**（cmd 里跑，Qt6 版命令；Qt5 只改 `-B`、`CMAKE_PREFIX_PATH` 两处开关）：

```bat
call "E:\IDE_FOR_ALL\visual studio 2019 professional\VC\Auxiliary\Build\vcvars64.bat"
set PATH=F:\Apps\QT\Tools\Ninja;%PATH%
set dep=F:/CODE/C++_code/PdfModule/3rdparty/poppler/deps-msvc
F:\Apps\QT\Tools\CMake_64\bin\cmake.exe -S F:/CODE/C++_code/PdfModule/3rdparty/poppler/poppler-24.03.0 -B %TEMP%\poppler_qt65_msvc_bld -G Ninja ^
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=cl -DCMAKE_CXX_COMPILER=cl ^
  -DCMAKE_PREFIX_PATH="F:/Apps/QT/6.5.3/msvc2019_64;%dep%" ^
  -DCMAKE_CXX_FLAGS="/DWIN32 /D_WINDOWS /W3 /GR /EHsc /utf-8" ^
  -DFREETYPE_INCLUDE_DIR_ft2build=%dep%/include/freetype2 ^
  -DFREETYPE_INCLUDE_DIR_freetype2=%dep%/include/freetype2 ^
  -DFREETYPE_LIBRARY=%dep%/lib/freetype.lib ^
  -DZLIB_INCLUDE_DIR=%dep%/include -DZLIB_LIBRARY=%dep%/lib/zlib.lib ^
  -DJPEG_INCLUDE_DIR=%dep%/include -DJPEG_LIBRARY=%dep%/lib/jpeg.lib ^
  -DOpenJPEG_DIR=%dep%/lib/cmake/openjpeg-2.5 ^
  -DENABLE_QT6=ON -DBUILD_QT6_TESTS=OFF -DENABLE_QT5=OFF -DBUILD_QT5_TESTS=OFF ^
  -DENABLE_CPP=OFF -DBUILD_CPP_TESTS=OFF -DENABLE_GLIB=OFF -DBUILD_GTK_TESTS=OFF ^
  -DENABLE_GOBJECT_INTROSPECTION=OFF -DENABLE_GTK_DOC=OFF -DENABLE_UTILS=OFF -DBUILD_MANUAL_TESTS=OFF ^
  -DENABLE_BOOST=OFF -DENABLE_LCMS=OFF -DENABLE_LIBTIFF=OFF -DENABLE_LIBCURL=OFF ^
  -DENABLE_NSS3=OFF -DENABLE_GPGME=OFF -DENABLE_ZLIB_UNCOMPRESS=OFF
F:\Apps\QT\Tools\CMake_64\bin\cmake.exe --build %TEMP%\poppler_qt65_msvc_bld
```

Qt5 版：`-B %TEMP%\poppler_qt515_msvc_bld`，`-DCMAKE_PREFIX_PATH="F:/Apps/Qt5.15.2/5.15.2/msvc2019_64;%dep%"`，`-DENABLE_QT5=ON -DBUILD_QT5_TESTS=OFF -DENABLE_QT6=OFF -DBUILD_QT6_TESTS=OFF`。

MSVC 下的几个坑：
- `-DCMAKE_CXX_FLAGS` 要写全 `/DWIN32 /D_WINDOWS /W3 /GR /EHsc /utf-8`：覆盖后不会自动继承默认的 `/EHsc`，少了它会满屏 C4530。
- 用 Qt6 头编调用方时要加 `/Zc:__cplusplus` 和 `/permissive-`（Qt 6.5 头里 `#error` 强制要求）。
- 依赖表：`poppler.dll` → `libfreetype-6`、`libjpeg-8`、`libopenjp2-7`、`libz-1` + 系统 DLL + `MSVCP140`/`VCRUNTIME140`/`VCRUNTIME140_1`；`poppler-qt6.dll` → `poppler.dll`、`Qt6Core`、`Qt6Gui`、`libfreetype-6`；`poppler-qt5.dll` → `poppler.dll`、`Qt5Core`、`Qt5Gui`、`Qt5Xml`、`libfreetype-6`。
- MSVC 的 DLL 没有 soname/版本后缀，名字就是 `poppler.dll` + `poppler-qt6.dll` / `poppler-qt5.dll`，导入库 `poppler.lib` + `poppler-qt6.lib` / `poppler-qt5.lib`。

产物收集（两次一样）：

| 来源 | 放到 |
|---|---|
| `<build>/poppler.dll`、`<build>/qtX/src/poppler-qtX.dll` | `bin/` |
| `deps/bin/libz-1.dll` | `bin/` |
| `<build>/poppler.lib`、`<build>/qtX/src/poppler-qtX.lib` | `lib/` |
| `poppler-24.03.0/qtX/src/*.h` + `<build>/qtX/src/poppler-export.h`、`poppler-version.h` | `include/poppler/qtX/` |

（`qt65-msvc/bin`、`qt515-msvc/bin` 与 mingw 前缀保持同样结构：只放 poppler 自己的 DLL + `libz-1.dll`；`libfreetype-6 / libjpeg-8 / libopenjp2-7` 及其传递依赖直接从 `mupdf/msvc2019_64/bin` 取，运行时 PATH 要带上它。）

## PdfModule 的预设要加的缓存变量

```
# ---- MinGW ----
# Qt6（F:\Apps\QT\6.5.3\mingw_64 + GCC 11.2）
-DSC_PDF_QT_MAJOR=6
-DSC_POPPLER_ROOT=F:/CODE/C++_code/PdfModule/3rdparty/poppler/qt65-mingw
-DSC_PDF_MUPDF_ROOT=F:/CODE/C++_code/PdfModule/3rdparty/mupdf/mingw64

# Qt5（F:\Apps\Qt5.15.2\5.15.2\mingw81_64 + GCC 8.1）：只换这两项
-DSC_PDF_QT_MAJOR=5
-DSC_POPPLER_ROOT=F:/CODE/C++_code/PdfModule/3rdparty/poppler/qt515-mingw

# ---- MSVC 2019（vcvars64.bat 环境 + -G Ninja -DCMAKE_C_COMPILER=cl -DCMAKE_CXX_COMPILER=cl）----
# Qt6（F:\Apps\QT\6.5.3\msvc2019_64）
-DSC_PDF_QT_MAJOR=6
-DSC_POPPLER_ROOT=F:/CODE/C++_code/PdfModule/3rdparty/poppler/qt65-msvc
-DSC_PDF_MUPDF_ROOT=F:/CODE/C++_code/PdfModule/3rdparty/mupdf/msvc2019_64

# Qt5（F:\Apps\Qt5.15.2\5.15.2\msvc2019_64）：只换这两项
-DSC_PDF_QT_MAJOR=5
-DSC_POPPLER_ROOT=F:/CODE/C++_code/PdfModule/3rdparty/poppler/qt515-msvc
```

- 源码里固定写 `<poppler/Poppler.h>`，CMake 探测到官方 `include/poppler/qt6/poppler-qt6.h` 或 `qt5/poppler-qt5.h` 后都会自动生成转发头（`SC_PDF_POPPLER_SHIM` 默认 ON）。
- `find_library(NAMES poppler-qt6 / poppler-qt5)`：MinGW 命中 `lib/libpoppler-qt6.dll.a` / `libpoppler-qt5.dll.a`；MSVC 命中 `lib/poppler-qt6.lib` / `poppler-qt5.lib`；MuPDF 命中 `lib/mupdf.lib`。
- `SC_PDF_COPY_POPPLER_RUNTIME` 默认 ON：把 `lib/` 同目录和 `../bin/` 下的 `*.dll` 拷到产物目录。
- MSVC 预设不要用 `Visual Studio 16 2019` 生成器（VS 不在注册表里，找不到），用 `cmd /c "call vcvars64.bat && cmake -G Ninja ..."` 的方式配置，实测 Qt6/Qt5 两次 configure 都能正确找到上述 `.lib` 并生成 shim 头。

## 运行时依赖与部署到 scChat（双库合并）

poppler 两个 DLL 的导入表（实测）：

- `libpoppler-135.dll` → `libfreetype-6`、`libjpeg-8`、`libopenjp2-7`、`libz-1`、`libgcc_s_seh-1`、`libstdc++-6`、`libwinpthread-1` + 系统 DLL
- `libpoppler-qt6-3.dll` → `libpoppler-135`、`libfreetype-6`、`libstdc++-6`、`Qt6Core`、`Qt6Gui` + 系统 DLL

对照 scChat 的 `G:\GitLocal\sc-chat2\build`：已有 Qt6Core/Qt6Gui 和 GCC 14.2 的 `libstdc++-6.dll / libgcc_s_seh-1.dll / libwinpthread-1.dll`。已逐个符号比对：poppler 两个 DLL 对这三个运行库的导入**全部被 GCC 14.2 版本满足（缺失 0 个）**。`libfreetype-6 / libjpeg-8 / libopenjp2-7` 与 `mupdf\mingw64\bin` 里的是同一批 MSYS2 包（同名同大小），所以相对 MuPDF 的增量只有 3 个 DLL：

**libpoppler-135.dll、libpoppler-qt6-3.dll、libz-1.dll**

（注意 zlib 两个名字：MuPDF 用 `zlib1.dll`，poppler 链接的是 `libz-1.dll`，两份都要留。）

所以 scChat build 目录最终要拷的 = `3rdparty/mupdf/mingw64/bin/` 的 18 个 DLL + 上面 3 个。**不要**带 GCC 16 的运行库（已清走），也不要覆盖 scChat build 里 14.2 的运行库。

### MSVC 版（给 MSVC 调用方；scChat 是 MinGW/Qt6，用不到这套）

- `poppler.dll` → `libfreetype-6.dll`、`libjpeg-8.dll`、`libopenjp2-7.dll`、`libz-1.dll` + 系统 DLL + `MSVCP140.dll`、`VCRUNTIME140.dll`、`VCRUNTIME140_1.dll`
- `poppler-qt6.dll` → `poppler.dll`、`Qt6Core.dll`、`Qt6Gui.dll`、`libfreetype-6.dll`
- `poppler-qt5.dll` → `poppler.dll`、`Qt5Core.dll`、`Qt5Gui.dll`、`Qt5Xml.dll`、`libfreetype-6.dll`

MSVC 调用方部署：`mupdf/msvc2019_64/bin` 的 18 个 DLL（libmupdf + freetype/jpeg/openjp2 及其传递依赖）+ 对应 `qtXX-msvc/bin` 的 3 个 DLL（`poppler.dll`、`poppler-qtX.dll`、`libz-1.dll`）；Qt6 还要 `Qt6Core/Gui.dll`，Qt5 还要 `Qt5Core/Gui/Xml.dll`；运行库 `MSVCP140 / VCRUNTIME140 / VCRUNTIME140_1` 一般装 VC++ 2015-2022 Redistributable x64 即可。

## 已实测

- GCC 11.2 对 `mupdf/mingw64` 头 + `libmupdf.dll.a` 编了一个调用 `fz_new_context()` 的小探针：编译、链接通过，运行输出 `FZ_VERSION=1.28.2`。
- MuPDF 依赖 DLL 对 `libstdc++-6 / libgcc_s_seh-1 / libwinpthread-1` 的导入符号全部被 scChat 的 GCC 14.2 运行时满足（缺失 0）。
- poppler 24.03.0：上面的 configure + `cmake --build` 用 GCC 11.2 + Qt 6.5.3 实跑通过（149/149），产出 `libpoppler-135.dll`（3.85 MB）和 `libpoppler-qt6-3.dll`（0.88 MB），导入符号同样被 GCC 14.2 运行时满足。
- poppler-qt5：同一份源码用 Qt 5.15.2 mingw81_64 kit + GCC 8.1 实跑通过（149/149），产出 `libpoppler-135.dll`（3.83 MB）、`libpoppler-qt5-1.dll`（0.95 MB）。Qt5 的 PdfModule configure（`SC_PDF_QT_MAJOR=5`、`SC_POPPLER_ROOT=.../poppler/qt515-mingw`）exit 0，用 GCC 8.1 链接的测试程序在 PATH 带上 `mupdf\mingw64\bin` 后运行 exit 0（`Poppler::Document::load()` 返回 null，符合预期）。
- VS2019 实机位置：`E:\IDE_FOR_ALL\visual studio 2019 professional`（`VC\Tools\MSVC\14.29.30133`，cl 19.29.30158 x64，Windows SDK 10.0.19041.0 在 C 盘）；`vcvars64.bat` 环境 + Ninja 可用。
- MuPDF（MSVC）：`cl` 链接 `mupdf.lib` 编译 `fz_new_context()` 探针，运行输出 `FZ_VERSION=1.28.2`，exit 0。
- poppler-qt6（MSVC + Qt 6.5.3 msvc2019_64）：configure 16s 通过 → 149/149 编译链接通过 → `poppler.dll`（3,107,840 B）、`poppler-qt6.dll`（457,216 B）、`poppler.lib`（1,133,698 B）、`poppler-qt6.lib`（347,712 B）。探针调用 `Poppler::Document::load()` 编译链接通过，PATH 带 `qt65-msvc\bin` + Qt6 `bin` + `mupdf\msvc2019_64\bin` 运行 exit 0（返回 null）。
- poppler-qt5（MSVC + Qt 5.15.2 msvc2019_64）：configure 通过 → 149/149 通过 → `poppler-qt5.dll`（491,008 B）、`poppler-qt5.lib`（352,952 B）。探针运行 exit 0（编译需 `/std:c++17 /Zc:__cplusplus`，Qt6 还要 `/permissive-`）。
- MSVC + Ninja 对 PdfModule 做 Qt6 / Qt5 两次 configure 均 exit 0，分别识别到 `qt65-msvc/lib/poppler-qt6.lib` / `qt515-msvc/lib/poppler-qt5.lib` 和 `mupdf/msvc2019_64/lib/mupdf.lib`，并生成 `poppler/Poppler.h` shim。
- 已知限制：源码 `src/export/Html2PdfExporter.cpp` 用了 Qt6 专属的 `QStringConverter`，Qt5 下编译 PdfModule 本体需要给这处加 `#if QT_VERSION` 分支（属源码改动，未做）。

## 备注

- 项目根目录下的 `_doubao_cleanup/` 汇总了所有清理项：旧包（poppler-26.12.0 源码、MuPDF 1.27.1 包）、`mupdf_packages/`（20 个 MSYS2 原始包）、`mupdf_extra-dlls/`、`mupdf_extra-msys2-gcc16-runtime/`、`mupdf_libmupdf.a`（55 MB 静态库）、`mupdf_share/`、`mupdf_pkgconfig/`、`msvc_prefix_extra_dlls/`。本机的 F 盘下删除 API 不生效（只能移动/改名），确认无用后手动删掉整个 `_doubao_cleanup` 即可。
- `deps-msvc/include/zconf.h` 与 `deps-msvc/lib/cmake/openjpeg-2.5/OpenJPEGConfig.cmake` 是为 MSVC 单独准备/修补的；原始 `deps/` 未动。
- `%TEMP%` 下的构建/验证临时目录（`poppler_qt65_msvc_bld/`、`poppler_qt515_msvc_bld/`、`pdf_msvc/` 等 23 个）已清空；需要复现时按上面的命令重跑即可，源码已在 `3rdparty/poppler/poppler-24.03.0/`。