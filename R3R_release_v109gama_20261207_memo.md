# R3R-v1.0.9gama 发布记录（2026-12-07）

玩家指令（原话）：
1. 「请执行发布版编译，版本号为R3R-v1.0.9(后缀接第三个希腊字母，即α和β后面的)，
   随后打包压缩包（依然覆盖原有包并更改压缩包名称上面的时间日期）」
2. 「啊这，你还改了构建内容啊。其实我想如果这样你直接写一个英文"gama"上去就完事了，能改吗」

⇒ 最终版本串取**纯 ASCII 的 `R3R-v1.0.9gama`**，构建系统改动全部撤回。

## 一、版本与标签

- 版本串 = **`R3R-v1.0.9gama`**（全 ASCII）。
- 基线提交 **`802a896056`**（文档提交，含撤回与发布记录），标签 `R3R-v1.0.9gama` 指在该提交上，
  `git describe --tags` = `R3R-v1.0.9gama`（无 `-N-g` 后缀）。
- `build-release\generated\rev.cpp` 自证：
  - `_openttd_revision[] = "R3R-v1.0.9gama"`；
  - `_openttd_revision_hash[] = "802a8960563eed3a1ffffa1f9b3bf91b2f743287"`（与标签逐字一致）；
  - `_openttd_revision_modified = 0`、`_openttd_revision_tagged = 1`。
- 旧的 `R3R-v1.0.9γ` 标签**已删除**（从未推送）。

## 二、构建系统改动已全部撤回

第一版（γ）为了让非 ASCII 标签存活，改过两个文件：
`cmake\scripts\FindVersion.cmake`（`OUTPUT_FILE` + `file(READ)`）与
`src\os\windows\ottdres.rc.in`（`#pragma code_page(65001)`）。

改成 ASCII 之后这两处都不再需要，已在提交 **`a36c3a5006`** 中
`git checkout 8b9da74b3f --` 恢复为上游原状。当前 `git diff` 对这两个文件为空。

**带来一个额外好处**：rc.exe 的 ANSI 解码问题随之消失 ——
Windows 文件属性里的 `FileVersion` / `ProductVersion` 现在显示
**`R3R-v1.0.9gama`**（第一版 γ 显示的是 `R3R-v1.0.9Î³`）。

## 三、编译

- 发布树 `build-release\`（RelWithDebInfo + `/GL`，链接 `/INCREMENTAL:NO /LTCG`）。
- `R3R_release_build.cmd` 依赖 `vcvars64.bat`，后者调 `reg.exe` —— 本机沙箱将其列入
  程序黑名单（`PROGRAM BLOCKED BY SECURITY POLICY`），`INCLUDE/LIB` 设不上。
  故按既定办法手工设环境后直接调 ninja（未新建任何 `.cmd`）：

```
INCLUDE = SDK 10.0.26100.0 的 ucrt;um;shared;winrt + MSVC 14.51.36231 include
LIB     = SDK 10.0.26100.0 的 ucrt\x64;um\x64 + MSVC 14.51.36231 lib\x64
PATH    = MSVC bin\Hostx64\x64 + ninja
TEMP/TMP= D:\temp_ltcg
ninja -C build-release -j2 openttd.exe
```

- 结果：`[366/366] Linking CXX executable openttd.exe`（最终一轮 `[2/4]…[4/4]`）、`RC=0`、
  错误/警告 0。
- `build-release\openttd.exe` **23,990,272 B**（与 v1.0.9 同尺寸 ⇒ LTCG 生效）。

## 四、发布版自证

- 二进制扫描：版本区 `R3R-v1.0.9gama\0\0`，该区域**无非 ASCII 字节**。
- 探针全清（`R3R_debug.log` / `CPL-SCAN` / `FOLDCHK` / `LOCO-MOVE` / `RESV-NOBOOK` /
  `DISP-POOL` 均 0 命中）。
- 资源版本：`FileVersion = ProductVersion = R3R-v1.0.9gama`。
- 解压实跑：包内 `openttd.exe -D` 首行
  `dbg: [net:3] Starting dedicated server, version R3R-v1.0.9gama`，
  无 `No available language packs`（KI-722 未复发）。

## 五、打包

- 以 v1.0.9 的完整包为基底**逐条目重写**（该基底已完整包含全部 142 个条目）：
  只替换 `openttd.exe` 与 `lang\*.lng`（66 个，取自 `build-release\lang\`），
  其余条目（含玩家自加的 `R3R教程.pptx`）原样保留。
- 包内根目录随版本改名：`OpenTTD-R3R-v1.0.9\` → `OpenTTD-R3R-v1.0.9gama\`。
- 新包：**`R3R-v1.0.9gama-win64-2026-12-07.zip`**
  **17,420,390 B** / `sha256 d0314efa66061f590aa9ac942257455b1eba8551dcee5078cff539cc90fe46d9`。
  - **142 条目**、`testzip()` = None、66 个 `lng`、
    包内 `openttd.exe` 与构建树**逐字节相同**。
- 按玩家「覆盖原有包」的口径：旧包 `R3R-v1.0.9-win64-2026-12-06.zip` 与
  第一版 `R3R-v1.0.9γ-win64-2026-12-07.zip` **均已删除**，工作区只留本包。
  需要回退旧版时用标签 `R3R-v1.0.9` 重编即可。

## 六、本版包含的修复

- KI-764 车底链头 + 机车链尾的出库卡死（`parked-caronly` 加真牵引力判据）。
- KI-765 正向无驾驶室也置 `TCF_NO_DRIVING_CAB`（限 32 km/h，玩家拍板 U-540-1）。
- KI-766 解挂互锁只限制同向脱离（玩家拍板 U-540-7）。
- KI-763 挂接寻路不再冲进第三方预留（归属校验 + 进格硬防线）。
- KI-759（并行工作）`DeleteVehicleOrders` 在"共享表但本车不在环上"时只摘指针，
  修 `RemoveFromShared` 空指针写崩溃。

## 七、未做

- `git push`（含标签）。
- 双端联机实测：只在单机/专用服务器启动层面验证了版本与语言包。

## 八、备注（命名）

玩家给出的拼写是 **"gama"**（单 m）。标准英文拼写是 "gamma"。
本版严格按玩家原话使用 `gama`；若之后希望改成 `gamma`，只需重打标签并重编，
不影响任何游戏逻辑。

## 九、回退口径（重要）

- 标签 **`R3R-v1.0.9gama`** 指向 **`802a896056`**，这正是 `build-release\openttd.exe`
  构建所用的提交（exe 内 `_openttd_revision_hash` 逐字等于它）。
  想回到本版二进制对应的源码：`git checkout R3R-v1.0.9gama`。
- 其后的 `23abb5819f` 是**纯文档提交**（只补写包体积与 sha256），不参与构建；
  因此在该提交上 `git describe --tags` 会显示 `R3R-v1.0.9gama-1-g23abb5819f`，
  这只影响"下次内测构建的版本串"，对已发布的 exe 没有任何影响。
- 旧版本回退：`R3R-v1.0.9` 标签仍在，可重编复现上一版。
