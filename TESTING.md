# Windows ARM64 平板定制版测试与验收指南（Xiaomi Book S 12.4 + Apollo）

本分支（`feat/win-arm64-tablet`）针对 **Xiaomi Book S 12.4**（Snapdragon 8cx Gen 2 / Adreno 680 / Windows 11 ARM64 / 2560×1600 @ 60Hz / 小米灵感笔）配合 **x64 Windows + Apollo** 主机做了 Windows 输入与光标层定制。

---

## 1. 获取与安装 ARM64 构建产物

1. 打开 GitHub Actions（`Dusk-islumi/moonlight-qt` → Actions → `Build` 或 `Build - Windows and macOS`），选择最新成功的运行记录。
2. 下载 Artifact：`Moonlight-Windows-arm64-<sha>`（或单文件便携压缩包 `MoonlightPortable-Windows-arm64-<sha>`）。
3. 将压缩包解压到平板任意目录（例如 `C:\Tools\Moonlight-ARM64\`）。
   - 如希望配置与原版 Moonlight 隔离（便携模式），将目录内的 `portable.dat.inactive` 重命名为 `portable.dat`，配置将读写同目录 `Moonlight.ini`。
   - 否则默认读写用户目录配置（`%APPDATA%\Moonlight Game Streaming Project\Moonlight.ini` 或注册表 `HKCU\Software\Moonlight Game Streaming Project\Moonlight`）。
4. 直接运行 `Moonlight.exe`。可在任务管理器 → 详细信息（添加“体系结构”列）确认其以 **ARM64** 原生运行（非 x64 仿真）。

---

## 2. 被控主机（Apollo）侧必需配置

在 x64 Windows 主机的 Apollo Web UI 中确认以下选项：

1. **原生笔/触控注入（必需，C1 / C3 前提）**
   - `Input` → `Native pen/touch input`（`native_pen_touch`）= **`enabled`**
   - 确保主机已安装 Apollo 所需的虚拟触控/笔驱动（Windows 10/11 需支持 `InjectSyntheticPointerInput` 且以服务权限运行）。
   - 串流建立后，在客户端日志中应看到：
     ```text
     Host feature flags: 0x... (LI_FF_PEN_TOUCH_EVENTS=yes, ...)
     ```
     若显示 `LI_FF_PEN_TOUCH_EVENTS=no`，说明主机未开启或未成功协商原生笔/触控能力，客户端不会接管 `WM_POINTER`。

2. **虚拟显示器分辨率与刷新率**
   - Apollo 内置虚拟显示器（Virtual Display / VDD）：为本客户端配置或允许自动协商 **`2560x1600 @ 60Hz`**（16:10 匹配 Xiaomi Book S 12.4 原生分辨率，避免黑边缩放误差）。
   - 若作为副屏使用，可在 Apollo 中对该客户端启用虚拟显示器，并将 Windows 显示设置设为“扩展这些显示器”。

3. **光标合成（与 C2 二选一，防止双光标重影）**
   - **方案 A（推荐，副屏低延迟本地光标）**：
     - Moonlight 客户端：勾选 **Optimize mouse for remote desktop instead of games** 与 **Always show local cursor (remote desktop / second screen)**（默认已勾选）。
     - Apollo 主机端：关闭光标捕获/合成（例如 `Hide cursor` / `Capture cursor = disabled` / 不将主机光标合成进视频帧）。
     - 效果：仅看到零延迟的本地 Windows 光标（注意：光标形状固定为本地系统箭头/文本光标，不同步主机自定义形状）。
   - **方案 B（需要主机真实光标形状，如画笔圆圈/PS 选区工具）**：
     - Apollo 主机端：保持光标合成开启。
     - Moonlight 客户端：取消勾选 **Always show local cursor**（或串流中按 `Ctrl+Alt+Shift+C` 临时隐藏本地光标）。
     - 效果：仅看到视频帧中合成的主机光标（延迟约 1 帧，但形状完整）。
   - 若两侧同时开启，画面中会同时出现本地与远端两个光标（这是协议预期行为，并非 bug）。

---

## 3. Moonlight 客户端推荐设置

- **Basic Settings**：
  - Resolution：`2560x1600`（Native），FPS：`60 FPS`
  - Display mode：`Borderless windowed` 或 `Fullscreen`（单屏副屏均可）
  - V-Sync：开启（副屏桌面流畅）
- **Input Settings**：
  - `Optimize mouse for remote desktop instead of games`：副屏/桌面模式 **勾选**
  - `Always show local cursor (remote desktop / second screen)`：按上节“方案 A / B”选择（默认勾选）
  - `Use touchscreen as a virtual trackpad`：**取消勾选**（确保 `absoluteTouchMode = true` 走原生触控）
  - `Use native Windows WM_POINTER multi-touch (opt-in)`：**默认取消勾选**，先按第 4.3 节完成触屏诊断日志验证；仅当诊断确认 SDL2 只能上报 1 根手指时再勾选（或在 `Moonlight.ini` 设置 `native_touch_wmpointer=enabled`）。

---

## 4. 逐项验证清单

启动 Moonlight 建议临时收集日志以便核对诊断信息（命令行启动或在 `%TEMP%\Moonlight-*.log` 查看最新日志文件）。

### 4.1 C1 —— 小米灵感笔原生透传
- [ ] **未捕获时的首次点击**：窗口未激活输入捕获时，用笔轻点视频区 → 正常激活输入捕获（无卡死）。
- [ ] **无双击现象**：在主机桌面/画图/OneNote/CSP 中单次落笔点击 → 只触发一次落点，不产生额外合成鼠标双击。
- [ ] **单路径无重复事件**：检查 Moonlight 日志，应出现：
  - `Native Win32 WM_POINTER hook enabled (...)`
  - `Win32 WM_POINTER pen active (first pen event sent, pointerId=...)`
  - 如 SDL 同时收到 `"pen"` 触摸事件，日志中仅应出现一次 `Skipping SDL "pen" touch event (owned by native Win32 WM_POINTER pen hook)`，绝不重复调用 `LiSendPenEvent()`。
- [ ] **压感连续**：轻重运笔时笔触粗细/透明度平滑变化，无压感突然归零或双落点抖动。
- [ ] **倾斜角**：倾斜笔杆（在支持倾斜的画笔如铅笔/马克笔下）方向与倾角正确跟随，无镜像翻转。
- [ ] **悬停**：笔尖悬停在屏幕上移动，主机光标/笔迹预览平滑跟随，且**本地光标不闪烁**；笔离开感应距离后发送 `HOVER_LEAVE`。
- [ ] **笔杆侧键与橡皮擦**：按住笔杆侧键（`PEN_FLAG_BARREL`）触发 `LI_PEN_BUTTON_PRIMARY`；若笔或驱动上报橡皮擦标志（`PEN_FLAG_ERASER`/`PEN_FLAG_INVERTED`）则切换橡皮擦。
- [ ] **无 Windows Ink 水波纹**：首次落笔后本地不再弹出 Windows Ink 点击圆圈/长按反馈。
- [ ] **高采样率快速划线**：快速画弧线不出现折线断层（`GetPointerPenInfoHistory` 历史回放生效）。

### 4.2 C2 —— 副屏模式本地光标可见
- [ ] **持续可见**：在 `Optimize mouse for remote desktop` + `Always show local cursor` 下串流，本地系统光标始终可见。
- [ ] **移动同步**：60Hz 下移动外接鼠标，本地光标与主机 UI 高亮/响应视觉同步，无明显滞后。
- [ ] **跨边界不闪烁**：窗口化或副屏移出/移入视频区时，光标不闪烁消失；移出视频区后恢复为系统箭头。
- [ ] **笔悬停不闪烁**：用灵感笔在串流画面上方悬停划过，系统光标不因 hover 出现闪现/隐藏循环。
- [ ] **单/双光标核对**：Apollo 关闭光标合成时仅见 1 个光标；开启光标合成时可见 2 个光标（符合预期）。
- [ ] **快捷键兼容**：串流中按 `Ctrl+Alt+Shift+C` 可临时切换隐藏/显示本地光标。

### 4.3 C3 —— 触屏诊断与原生多点触控
1. **第一步（默认关闭 `Use native Windows WM_POINTER multi-touch`）**：
   - 确保取消勾选 `Use touchscreen as a virtual trackpad`（即 `absoluteTouchMode = true`）。
   - 在主机打开 Windows 自带“画图”或触控测试页，用**三根手指同时按下并滑动**。
   - 查看 Moonlight 日志中的 `[TouchDiag/SDL]` 与 `[TouchDiag/Abs]` 输出：
     - 检查 `Host feature flags` 是否含 `LI_FF_PEN_TOUCH_EVENTS=yes`。
     - 检查三指滑动期间出现了几个不同的 `fingerId`（及 `activeFingers` 最大值）：
       - **若出现 3 个不同 `fingerId` 且主机画出 3 条独立轨迹**：说明当前 SDL2 路径已原生支持多点触控，保持 `native_touch_wmpointer` 关闭即可。
       - **若只出现 1 个 `fingerId` 或主机只有 1 条轨迹**：进入第二步。
2. **第二步（启用 opt-in `WM_POINTER` 原生多点）**：
   - 在设置页勾选 `Use native Windows WM_POINTER multi-touch (opt-in)`（或在 `Moonlight.ini` 设置 `native_touch_wmpointer=enabled`），重新发起串流。
   - 验证：
     - [ ] 日志出现 `Native Win32 WM_POINTER hook enabled (..., native_touch_wmpointer=enabled, ...)` 及 `[TouchDiag/WM_POINTER] event=DOWN pointerId=... active=1/2/3`。
     - [ ] 主机“画图”/触控测试中，三指同时按下滑动出现 **3 条独立轨迹**。
     - [ ] 单指点按图标/按钮只触发一次点击，**不产生双击**。
     - [ ] 手掌轻靠屏幕（无 `POINTER_FLAG_CONFIDENCE` 标志）被过滤/取消，**不导致光标跳跃或误点击**。
     - [ ] 切换勾选 `Use touchscreen as a virtual trackpad`（relative touch 模式）时，触控板手势行为与上游完全一致（不受 `WM_POINTER` 路径干扰）。

---

## 5. 已知限制

1. **压感量化为 1024 级**：Windows `WM_POINTER` (`POINTER_PEN_INFO.pressure`) API 固定输出 `0..1024` 整型范围，小米灵感笔的硬件 4096 级压感会在系统/Win32 层被量化为 1024 级后再归一化到 `[0.0, 1.0]` 发送。
2. **笔侧键仅映射单键**：Win32 `POINTER_PEN_INFO.penFlags` 仅提供单一 `PEN_FLAG_BARREL` 标志位，因此只映射到 `LI_PEN_BUTTON_PRIMARY`；小米灵感笔的第二颗侧键（若硬件上报为独立按键或快捷键）无法通过 `WM_POINTER` 区分并映射到 `SECONDARY`/`TERTIARY`。
3. **本地光标形状无法同步**：Moonlight/GameStream/Sunshine 协议没有独立的 cursor shape 通道，开启 `Always show local cursor` 时客户端只能显示本地 Windows 系统光标（默认箭头/文本），无法随主机内容变为画笔圆圈、手型或缩放箭头；如需自定义形状需自行提供本地 PNG 光标资源，或改用主机光标合成（关闭本地光标显示）。
4. **触屏多点硬件实测待确认**：本次构建环境未连接 Xiaomi Book S 12.4 真机，因此 SDL2 在该机触屏上的实际多点上报上限需按第 4.3 节用真机日志确认；默认以诊断模式运行，若 SDL2 退化为单指则可直接开启内置的 opt-in `WM_POINTER` `PT_TOUCH` 多点路径。
