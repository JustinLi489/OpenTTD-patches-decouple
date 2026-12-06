# R3R-v1.0.9γ 发布记录（2026-12-07）

玩家指令（原话）：「请执行发布版编译，版本号为R3R-v1.0.9(后缀接第三个希腊字母，即α和β后面的)，
随后打包压缩包（依然覆盖原有包并更改压缩包名称上面的时间日期）」。

## 一、版本与标签

- 版本串 = **`R3R-v1.0.9γ`**（α 之后的第三个希腊字母 γ，U+03B3）。
- 基线提交 **`365de2a34f`**，标签 `R3R-v1.0.9γ` 直接指在该提交上
  （不是先建 exe 再移标签），`git describe --tags` = `R3R-v1.0.9γ`（无 `-N-g` 后缀）。
- `build-release\generated\rev.cpp` 自证：
  - `_openttd_revision[] = "R3R-v1.0.9γ"`（源文件里是 UTF-8 字节 `CE B3`）；
  - `_openttd_revision_hash[] = "365de2a34fb9874ba440be9edf377cf3cd741cce"`；
  - `_openttd_revision_modified = 0`、`_openttd_revision_tagged = 1`。

## 二、先修了构建系统的一个真实缺陷（提交 `365de2a34f`）

首次编译出来的版本串是 **`R3R-v1.0.9纬`**，不是 γ。根因：
`cmake\scripts\FindVersion.cmake` 用 `execute_process(OUTPUT_VARIABLE ...)` 取
`git describe` 的结果，而 **Windows 上 CMake 用系统 ANSI 代码页（本机 CP936）解码子进程
stdout**：γ 的 UTF-8 字节 `CE B3` 被当成 GBK 解成「纬」，写进 rev.cpp 时又编码回 UTF-8
（`E7 BA AC`）⇒ exe 里就是「纬」。

修法（保持标签为正确的 UTF-8）：

1. `cmake\scripts\FindVersion.cmake`：`git describe` 改为
   `OUTPUT_FILE` 写临时文件 + `file(READ)` 读回 + `string(STRIP)`，原始字节不再经过代码页
   转换；用完 `file(REMOVE)`。
2. `src\os\windows\ottdres.rc.in`：加 `#pragma code_page(65001)` 声明本文件是 UTF-8。

修后 `rev.cpp` 逐字节正确，exe 内 `R3R-v1.0.9` 之后紧跟 `CE B3`（UTF-8 γ）。

**已知限制（不影响游戏内版本）**：rc.exe 10.0.10011 对 `#pragma code_page(65001)` 无效，
资源里的 FileVersion/ProductVersion 仍按 CP1252 解码，显示为 `R3R-v1.0.9Î³`。
游戏内、控制台、日志里的版本串取自 `rev.cpp`，全部正确。要修只能等工具链支持 UTF-8 资源，
或把版本串改成 ASCII（与玩家要求冲突），故本轮保留该限制并记录在此。

## 三、编译

- 发布树 `build-release\`（RelWithDebInfo + `/GL`，链接 `/INCREMENTAL:NO /LTCG`）。
- `R3R_release_build.cmd` 依赖 `vcvars64.bat`，而后者调 `reg.exe` —— 本机沙箱把它列入
  程序黑名单（"PROGRAM BLOCKED BY SECURITY POLICY"），`INCLUDE/LIB` 设不上。故按既定
  办法手工设环境后直接调 ninja（未新建任何 `.cmd`）：

```
INCLUDE = SDK 10.0.26100.0 的 ucrt;um;shared;winrt + MSVC 14.51.36231 include
LIB     = SDK 10.0.26100.0 的 ucrt\x64;um\x64 + MSVC 14.51.36231 lib\x64
PATH    = MSVC bin\Hostx64\x64 + ninja
TEMP/TMP= D:\temp_ltcg        (LTCG 需要 GB 级临时空间)
ninja -C build-release -j2 openttd.exe
```

- 结果：`[366/366] Linking CXX executable openttd.exe`、`RC=0`、错误/警告 0。
- `build-release\openttd.exe` **23,990,272 B** —— 与上一版发布（v1.0.9，23,990,272 B）
  同尺寸 ⇒ **LTCG 已生效**（未生效的形态是 30 MB 级）。

## 四、发布版自证

- 版本串（二进制扫描）：`R3R-v1.0.9` 后紧跟 `CE B3`、`00 00`；
  `utf8 γ` 命中，`纬`（`E7 BA AC`）命中 **0**。
- 探针全清（`R3R_debug.log` / `CPL-SCAN` / `FOLDCHK` / `LOCO-MOVE` / `RESV-NOBOOK` /
  `DISP-POOL` 均 0 命中）。
- 解压实跑：包内 `openttd.exe -D` 首行
  `dbg: [net:3] Starting dedicated server, version R3R-v1.0.9γ`，
  无 `No available language packs`（KI-722 未复发）。

## 五、打包

- 以原包 `R3R-v1.0.9-win64-2026-12-06.zip` 为基底**逐条目重写**：
  只替换 `openttd.exe` 与 `lang\*.lng`（66 个，取自 `build-release\lang\`），
  其余条目（含玩家自加的 `R3R教程.pptx`）原样保留。
- 包内根目录随版本改名：`OpenTTD-R3R-v1.0.9\` → `OpenTTD-R3R-v1.0.9γ\`
  （与 v1.0.8→v1.0.9 的命名惯例一致）。
- 新包：**`R3R-v1.0.9γ-win64-2026-12-07.zip`**
  **17,419,808 B** / `sha256 3c07ecd861eeccc1ec977daf9e7b4d4de30a4df6300536154e82c126a3fa8140`。
  - **142 条目**（与原包一致）、`testzip()` = None、66 个 `lng`、
    包内 `openttd.exe` 与构建树**逐字节相同**（sha256 比对通过）。
- 按玩家「覆盖原有包」的口径，**旧包 `R3R-v1.0.9-win64-2026-12-06.zip` 已删除**；
  需要回退时用标签 `R3R-v1.0.9` 重编即可。

## 六、本版包含的修复

- KI-764 车底链头 + 机车链尾的出库卡死（`parked-caronly` 加真牵引力判据）。
- KI-765 正向无驾驶室也置 `TCF_NO_DRIVING_CAB`（限 32 km/h，玩家拍板 U-540-1）。
- KI-766 解挂互锁只限制同向脱离（玩家拍板 U-540-7）。
- KI-763 挂接寻路不再冲进第三方预留（归属校验 + 进格硬防线）。
- KI-759（并行工作）`DeleteVehicleOrders` 在"共享表但本车不在环上"时只摘指针，
  修 `RemoveFromShared` 空指针写崩溃。
- 构建：非 ASCII 标签在 rev.cpp / 资源中的编码修复（见 §二）。

## 七、未做

- `git push`（含标签）——本轮未推送。
- 双端联机实测：本版只在单机/专用服务器启动层面验证过版本与语言包，未做联机复测。
- 资源 FileVersion 的 γ 显示（见 §二末的已知限制）。
