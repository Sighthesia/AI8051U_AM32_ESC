
# Keil C251（AI8051U / STC32 工程）
- Wine prefix：`~/.local/share/c251-wine`
- UV4：`~/.local/share/c251-wine/drive_c/users/Sighthesia/AppData/Local/Keil_v5/UV4/UV4.exe`
  `WINEPREFIX=~/.local/share/c251-wine wine "<UV4.exe 路径>" -r AI8051U_DirectApp.uvproj -t <TargetName> -j0 -o /tmp/opencode/build.log`
- 编译后必须查 `Program Size:` 和 `Error(s)` 两行确认结果；`fixme:` 开头的 Wine 输出是噪声，可忽略
- 现有 target：`DirectApp`（默认安全镜像）、`BenchRun`（台架模式）

