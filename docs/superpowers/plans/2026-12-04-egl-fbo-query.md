# BGFX EGL 的 FBO 和 Query 修复计划

> 执行时使用 executing-plans 按复选框逐项推进。每个改动先跑失败用例，再验证修复和对照组。

**目标**  
修复 BGFX 在 EGL 窗口交换链上使用主 context 的 Query，以及跨 context 创建、绑定或删除离屏 FBO 的问题。

**设计**  
先让 EGL 窗口 view 对无法安全提交的 Query 降级，保留主 context 的 GPU 计时和遮挡查询。再约束 EGL 的 context 切换，让窗口绘制、呈现和读回使用该窗口的 context，并让离屏资源管理回到主 context。

**技术栈**  
BGFX API 154、C++、OpenGL 3.3 构建下限、EGL/X11、WSL2、Mesa llvmpipe、Conan 2。

**依据**  
[行为契约](#行为契约) · [FBO 实测](/E:/Programming/_artifacts/bgfx-egl-context-1GJteq/fbo-check.txt) · [Query 实测](/E:/Programming/_artifacts/bgfx-egl-context-1GJteq/native-query.txt)

## 行为契约

- 以 fork 的 `621c614e03a3` 为基线。真实绘制切换遵循 `dd57882e5` 的 VAO 顺序，在旧 context 删除，切换后在目标 context 创建并绑定。
- 主 context 的离屏 FBO 在主 context 创建、绑定、resolve 和销毁。窗口交换链使用各自的 EGL context 和默认 FBO `0`。同一个临时 FBO 在同一个 context 创建、使用和释放。
- `flip()` 和窗口截图属于临时切换。它们返回时主 context 已恢复。交换缓冲和像素读回仍在目标窗口的 context 完成。
- EGL 窗口 view 保留正常绘制和 CPU 统计。窗口 view 的 GPU 时间不可用，遮挡查询不发 GL 指令，`getResult()` 返回 `NoResult`。窗口 view 中带 `setCondition()` 的 draw 按无条件绘制处理，两种期望极性都应得到绘制。整帧 GPU 计时和主 context 的逐 view GPU 计时、遮挡判断继续走既有路径。
- 第一版选择窗口 Query 降级。当前项目只在离屏 MSAA 探测路径找到遮挡 Query 的使用。每窗口 Query 池需要单独管理对象销毁和异步结果归属，等窗口 Query 成为生产需求时再设计。
- BGFX 公共 API、产品的 `Runtime::fatal()`、Conan 的 `BX_CONFIG_DEBUG=1` 继续沿用。EGL 专属逻辑限定在 EGL 编译路径。共享 profiler 的默认调用行为保持一致。
- 基线实测覆盖 WSL2/X11/Mesa。Mesa 25.2.8 接受了跨 context 的 FBO 操作，所以 FBO 的失败判据用 EGL context ID 加像素断言。其它驱动的表现用同一套用例单独记录。

## 文件与交付顺序

| 任务 | 文件 | 交付 |
| --- | --- | --- |
| 0 | `tools/mxrender-egl-tests/probe.cpp`、`trace.c`、`run.sh` | 可重跑的失败用例和对照组 |
| 1 | `src/renderer_gl.cpp`、`src/renderer.h` | 窗口 Query 降级 |
| 2 | `src/renderer_gl.cpp`、`src/glcontext_egl.cpp`、`src/glcontext_egl.h` | 修复呈现、截图和资源阶段的 context 边界 |
| 3 | `src/renderer_gl.cpp` | 修正帧内 resolve 和主 backbuffer 收尾 |
| 4 | `packaging/conan/patches/`、`stage.py`、`source-lock.json`、`README.md` | 产出经集成验证的 Conan recipe revision |

任务 1 可独立验收。任务 2 和 3 各自有失败用例，两项验收后再更新 Conan 包。

## 任务 0　把现有复现变成回归测试

- [ ] 从现有 [probe.cpp](/E:/Programming/_artifacts/bgfx-egl-context-1GJteq/probe.cpp)、[trace.c](/E:/Programming/_artifacts/bgfx-egl-context-1GJteq/trace.c) 和 [run.sh](/E:/Programming/_artifacts/bgfx-egl-context-1GJteq/run.sh) 提取夹具。执行入口定为 `run.sh /absolute/path/to/bgfx-package`，从同一包取头文件和静态库，输出编译产物和日志目录。
- [ ] Query 用例以默认 fatal callback、无 GL 拦截器运行。FBO 用例拦截生成、attach、绑定和删除调用，用 `eglGetCurrentContext()` 记录 owner 与使用方。只分析 BGFX 初始化完成之后的测试日志。
- [ ] 在 `621c614e03a3` 的 Conan 包运行基础用例。两个窗口 Query 分别在 `glGetQueryObjectiv`、`glBeginQuery` 报 `0x502` 并停止，主 context 对照正常退出。FBO 的 resize 组记录窗口创建、主 context 绑定；截图组记录主 context 创建、窗口删除。两个 FBO 对照组始终在主 context。基线脚本将这些归属差异记作预期失败，启动错误和超时单列。
- [ ] 夹具让窗口 A、窗口 B 和离屏 RTT 绘制三种纯色，用中心像素断言读回的是哪个输出。给每个用例设置超时，捕捉 Query 队列卡住的情况。

## 任务 1　Query 只在所属 context 操作

涉及 [Profiler](/E:/Programming/bgfx-shaderc-fork/src/renderer.h:824)、[TimerQueryGL](/E:/Programming/bgfx-shaderc-fork/src/renderer_gl.h:1618)、[遮挡队列](/E:/Programming/bgfx-shaderc-fork/src/renderer_gl.cpp:8084)、[view 切换](/E:/Programming/bgfx-shaderc-fork/src/renderer_gl.cpp:8520)。

- [ ] 先加失败用例。依次提交主 context RTT、窗口 A、窗口 B、主 context RTT。窗口 A 提交遮挡 Query，窗口 B 分别对两个色块用 `setCondition(query, true)` 与 `setCondition(query, false)`，两者都必须画出来。另测同一 handle 在主 context 发出查询后转到窗口，再回主 context 查询。窗口阶段返回 `NoResult`，下一次主查询仍能返回有效结果。
- [ ] 给共享 `Profiler::begin` 增加内部形参 `bool _withGpuQuery = true`，用单独的 view 活动状态区分 CPU 统计和 GPU Query 索引。每个活跃 view 的 `end()` 都记录 CPU 结束时间。有合法索引时才结束 GPU timestamp 并读结果。窗口 CPU-only 的 `gpuTimeBegin`、`gpuTimeEnd`、`gpuFrameNum` 都填 `0`，防止复用数组时留下上一帧数据。
- [ ] 在 GL 提交循环从目标 `FrameBufferGL::m_swapChain` 判断是否为 EGL 窗口 view，判断独立于 VAO 支持。先在旧 context 结束旧 view profiler，随后切 context。开始新 view 时使用 `profiler.begin(view, !eglWindowView)`。整帧 timer 的首尾及结果回收都保留在主 context。
- [ ] 将实际发查询的条件收紧为 `hasOcclusionQuery && !eglWindowView`。窗口 draw 照常提交，通过现有 `OcclusionQueryGL::invalidate(handle)` 标记旧的待处理结果，再把对应公开结果写成 `INT32_MIN`（`NoResult`）。窗口路径不调用 `glBeginQuery`、`glEndQuery` 或 ring buffer 入队。无效旧条目由主 context 的 `resolve()` 消费。
- [ ] 窗口条件 draw 在 `isVisible()` 之前短路，让两种期望极性都执行，同时避免在窗口 context 触发 `resolve()`。主 context 条件判断保持既有行为。
- [ ] 验证窗口路径没有 GL Query 调用，两种窗口 Query 测试无拦截器运行时均退出 `0`。主 context 对照仍得到有效 Query 结果。连续运行超过 Query 队列容量的帧数，确认没有等待超时、陈旧结果或 GPU 字段串到另一 view。
- [ ] 形成独立变更 `Keep EGL window queries out of the main context pools`。

## 任务 2　让呈现和截图归还主 context

涉及 [flip()](/E:/Programming/bgfx-shaderc-fork/src/renderer_gl.cpp:3405)、[截图](/E:/Programming/bgfx-shaderc-fork/src/renderer_gl.cpp:3772)、[帧命令顺序](/E:/Programming/bgfx-shaderc-fork/src/bgfx.cpp:2907)、[EGL 切换和 swap](/E:/Programming/bgfx-shaderc-fork/src/glcontext_egl.cpp:737)。

- [ ] 加入默认帧前 flip、`BGFX_RESET_FLIP_AFTER_RENDER`、仅窗口 A/B 呈现、主 backbuffer 与辅助窗同帧呈现、同帧截图 A/B 并销毁离屏 FBO 的测试。断言 pre/post 资源操作在主 context，resize 新 FBO 的创建和绑定在同一 context，待销毁 FBO 的 owner 与删除调用的 context 相同。
- [ ] EGL `flip()` 先逐个呈现待更新的窗口。窗口循环完成后恢复主 context。如果主 backbuffer 也需呈现，恢复完成后才绑定 `m_backBufferFbo` 并 swap。仅有辅助窗口 present 的分支同样恢复主 context。保留每个窗口的 present 标志和 vsync 处理。

~~~text
每个待呈现窗口  →  切到该窗口的 context 再 swap
窗口循环结束    →  恢复主 context
主窗口待呈现    →  绑定主 backbuffer 再 swap
~~~

- [ ] EGL `requestScreenShot()` 在目标 context 读取像素。原生窗口读取其默认 read framebuffer；默认 backbuffer 截图使用主 context 的对应目标。`glReadPixels()` 返回后先恢复主 context，再执行回调。无效尺寸在切换前退出。同一帧多张截图保留原有顺序和回调参数。
- [ ] 检查 EGL `createSwapChain()`、`destroySwapChain()` 和 `m_current`。创建/销毁从主 context 进入。临时切换恢复正确的 context 和 draw/read surface。销毁当前 swap chain 时先离开它，随后不恢复已释放的 context。记录 `m_current` 的时机与 `eglMakeCurrent` 成功一致，沿用 EGL 的错误报告。
- [ ] 呈现和截图的临时切换期间无需操作 VAO。实际绘制切换继续沿用原修复。用两个窗口反复 resize、关闭和重开，核对 VAO 的创建、绑定、删除归属，以及没有恢复已关闭窗口的 EGL context。
- [ ] 复跑 resize 和同帧截图/删除。所有 owner 断言通过，截图中心像素与目标窗口一致。完成独立变更 `Restore the main EGL context after present and screenshots`。

## 任务 3　约束 resolve 和帧收尾的绑定

涉及 [setFrameBuffer()](/E:/Programming/bgfx-shaderc-fork/src/renderer_gl.cpp:4098)、[MSAA backbuffer resolve](/E:/Programming/bgfx-shaderc-fork/src/renderer_gl.cpp:4397)、[submitBlit()](/E:/Programming/bgfx-shaderc-fork/src/renderer_gl.cpp:8262)、[帧尾](/E:/Programming/bgfx-shaderc-fork/src/renderer_gl.cpp:9545)。

- [ ] 让一帧最后一个 view 分别为主 context 多采样 RTT 和 EGL 窗口，启用 `BGFX_RESET_MSAA_X4` 时记录主 backbuffer resolve 的 context 与读回颜色。另覆盖一个走临时 FBO 的纹理 blit 后备用例。
- [ ] 对照 `m_fbh`、`m_currentFbo`、`m_rtMsaa` 和实际 GL 绑定。旧目标的待处理 resolve/discard 在它所属 context 完成。每次切换后缓存反映新绑定。帧入口绑定好主绘制 framebuffer 后同步缓存，防止第一个 view 的 blit 还原到上一帧的 FBO。
- [ ] 帧尾先结束最后一个 view 的统计、debug group 和依赖旧目标的操作；再恢复主 context，执行主 backbuffer 的 `blitMsaaFbo()` 和主 backbuffer 捕获，最后结束整帧 GPU timer。窗口截图仍由独立的窗口读取路径处理。
- [ ] 临时 blit FBO 在原 context 成对创建和删除，并恢复该 context 的实际绘制 FBO。纹理 blit 后紧接主 context RTT 和窗口 draw，分别断言复制像素和下一 view 的颜色。
- [ ] 跑无 MSAA、有 MSAA 和截图读回矩阵。补跑 `mxr_bgfx_msaa_features gl results/gl-strict --strict-msaa4`、`mxr_bgfx_msaa_features gl results/gl-fallback --simulate-msaa-unsupported` 和已有 VAO 探针。形成独立变更 `Keep EGL framebuffer resolve and readback on their owning contexts`。

## 任务 4　更新 Conan 包并验证宿主

- [ ] 将已验证的 Query 和 FBO 改动回移到 `source-lock.json` 锁定的 API 154 源树。生成排在现有 VAO patch 后面的补丁，登记到 `stage.py`、`source-lock.json`，更新打包说明。核对 staged 树的相关函数和当前 fork 一致。
- [ ] 在 WSL/Linux 用已有的 Conan profile 生成 Debug 与 Release。若四个源仓已在本地，按 [打包说明](/E:/Programming/bgfx-shaderc-fork/packaging/conan/README.md:11) 使用 `--local-repos`。测试目录取实际安装前缀，记录 recipe revision、package ID 和 package revision。

~~~bash
stage=$(mktemp -d)/stage
python3 packaging/conan/stage.py "$stage"
for build_type in Debug Release; do
  conan create "$stage" --user internal --channel mxrender \
    -s:h "build_type=$build_type" -s:h compiler.cppstd=20
done
~~~

- [ ] 对两个包的安装前缀分别执行 `tools/mxrender-egl-tests/run.sh`。Debug 和开启 BX 断言的 Release 都必须通过。补跑 Windows/WGL 的编译及单窗口 smoke，以及产品现有的 Vulkan 或 D3D11 smoke。报告列出未覆盖的平台和驱动。
- [ ] 用显式依赖覆盖在产品验证新包。产品当前消费 `bgfx/1.154.0@mxsim/stable`，内部验证包为 `bgfx/1.154.0-mxrpatches.1@internal/mxrender`。从产品 build 日志核对链接的是新包，再跑 Qt 单 viewport resize、两个 viewport 交替呈现、独立预览窗开关、截图和离屏 MSAA 探测。如有采用独立 FBO 名称空间的驱动，用同一套用例补测。
- [ ] 记录基线和新包的归属日志、像素结果、Query 退出码和可回退的旧包 revision。产品依赖更新和发布单独交付。

## 验收表

| 检查 | 通过条件 |
| --- | --- |
| 窗口 GPU 计时 | 正常退出，窗口保留 CPU 统计且 GPU 字段为零，RTT 和整帧计时正常 |
| 窗口遮挡查询 | 跳过 GL 查询，两种条件极性都绘制，返回 `NoResult`；主 context 后续仍能取得新结果 |
| Resize | 新离屏 FBO 在主 context 创建、绑定和删除，读回新目标颜色 |
| 多窗口呈现和截图 | 像素对应目标窗口，截图后离屏 FBO 在主 context 销毁，VAO 归属正常 |
| MSAA、blit 和主 backbuffer | 主 backbuffer 收尾在主 context，临时 FBO 归属一致，RTT 和窗口颜色正确 |
| Conan 与产品 | 明确指定包 revision 可复现测试矩阵，产品 build 证明实际链接该版本 |