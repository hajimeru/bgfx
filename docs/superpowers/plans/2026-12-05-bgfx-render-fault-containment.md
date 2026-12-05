# BGFX 渲染故障处置收窄修复计划

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox syntax for tracking.

**目标**　已知局部故障只影响对应的查询、请求、资源或窗口。每一步都以故障注入验证正常输出、同步对象生命周期与恢复时机。

**设计依据**　对话中的两轮源码复查。第二轮的六项发现是本计划的主体。第一轮的普通 GL 三次停绘、EGL 错误归类和独立窗口被误丢帧作为共同验收条件。

**技术栈**　BGFX API 154、OpenGL/EGL、Vulkan WSI、Qt 5、Conan Debug/Release。保留 Qt 宿主现有同步接口契约、C++17 基线、统一日志前缀与 fault 编号。

## 0. 固定基线

- [ ] 记录 BGFX、MxRender 源仓和产品快照提交，实际安装包 revision、驱动、扩展和验证层配置。复跑现有 EGL 双窗口夹具，保存逐窗 present 序号、像素和故障编号。
- [ ] 建立只在测试构建启用的 Vulkan dispatch 注入。失败时在真实调用之前拦截返回，记录命令录制与提交、semaphore/fence 生命周期、每窗口 present 和 device idle 次数。先跑无注入控制组。
- [ ] 在 Qt 产品中固定相同的双窗口、resize、最小化和截图场景，记录独立窗口 B 的 present 序号、P95 与最大帧间隔。截图测试另记录请求回调次数和 Qt 定时器是否继续触发。

## 1. 修复 Vulkan 换链、提交失败和 device lost

位置　src/renderer_vk.cpp 的 SwapChainVK::createSwapChain、SwapChainVK::update、CommandQueueVK::kick、RendererContextVK::isDeviceRemoved，配套状态在 src/renderer_vk.h。设备退出涉及 src/bgfx.cpp 的 Context::retireRemovedRenderer。

- [ ] 分别注入第一和第二个呈现 semaphore 创建失败、附件或 framebuffer 创建失败、vkEndCommandBuffer 失败，以及 vkQueueSubmit 的资源分配失败和 VK_ERROR_DEVICE_LOST。断言原始返回值、提交计数、fence wait 次数、呈现和清理对象数。
- [ ] 逐项传播 VkResult。新一代窗口资源准备完整后才发布。失败时清理本次已创建的对象并保持该窗口可进入重建，避免使用半初始化句柄。显式记录 oldSwapchain 已退役的情形。传入 oldSwapchain 的创建调用即使失败也会退役旧链，恢复路径按这个语义处理。
- [ ] 提交成功才登记 in-flight、推进成功提交计数和等待对应 fence。失败时按 acquire image、semaphore 与 fence 各自的所有权收尾。已 reset 但未提交的 fence 不纳入 GPU 完成等待。确认设备丢失则停用旧设备，受控退出或降级。
- [ ] 用同步验证层复测失败注入与无故障路径。验收包括无重复回收、无失败后误等 fence、A 重建失败期间 B 可继续呈现，以及故障撤掉后 A 可重新创建。单独记录真实设备丢失与模拟注入的覆盖。

[Vulkan 换链与 oldSwapchain](https://docs.vulkan.org/spec/latest/chapters/VK_KHR_surface/wsi.html)
[Vulkan 队列提交返回值](https://docs.vulkan.org/refpages/latest/refpages/source/vkQueueSubmit.html)

## 2. 缩小 Vulkan 换链等待范围

位置　src/renderer_vk.cpp 的 SwapChainVK::{update,createSwapChain,present,releaseSwapChain} 与 FrameBufferVK::acquire，状态见 src/renderer_vk.h。此项依赖第 1 项。

- [ ] 用 A 快速 resize、最小化恢复、移到另一显示器或交换链失效，测 B 的帧间隔、缺帧、device idle 调用与耗时、待回收交换链数量。
- [ ] 在实际启用的 swapchain maintenance 能力下，按旧交换链 generation 关联 GPU 完成状态和呈现 fence，延迟回收到两者都允许释放。校验 acquire 与 present 返回错误时图像及 semaphore 的归属和 fence 是否会通知。支持路径移除该窗口重建时的无条件 device idle。
- [ ] 合并同一窗口连续尺寸变更。对缺少可验证退休能力或仍需驱动规避的环境保留现有同步后备，记录触发次数。零尺寸窗口等有效尺寸后再重建。
- [ ] 用实际驱动和验证层测试扩展开启与关闭。支持路径要求 A 的旧交换链仍待回收时 B 能连续呈现，且窗口重建无无条件 device idle。报告性能基线、退役队列和兼容路径结果。

[Khronos 呈现 fence 规范](https://docs.vulkan.org/refpages/latest/refpages/source/VkSwapchainPresentFenceInfoKHR.html)

## 3. GL 查询与可选调试标记局部降级

位置　src/renderer_gl.h 的 TimerQueryGL，src/renderer_gl.cpp 的 Query 初始化、OcclusionQueryGL、setMarker 和 setName。

- [ ] 注入查询池首项迟迟未就绪、查询对象只创建一部分就失败，以及 glInsertEventMarker / glObjectLabel 报错。每个场景断言画面仍能推进和下一条 GL 调用的错误归因。
- [ ] 非阻塞回收已完成查询。池满时本次 GPU 采样标为不可用，保留 CPU 统计；遮挡查询不可用时让两种 setCondition 极性都继续绘制。GPU 仍在使用的槽位保留到自然完成。初始化失败关闭对应查询能力并清理部分分配。
- [ ] 隔离诊断标记的 API 错误。既有 pending 错误按原边界处理，当前标记失败只影响该标记。开发严格模式仍能暴露错误。
- [ ] 复测主窗口和副窗口 Query、两种遮挡条件极性、严格模式与双窗口 present。压力用例在查询保持未就绪时仍应推进多个有效帧。

## 4. 截图和读回明确终态，再迁移交互调用

位置　BGFX 的 src/renderer_gl.cpp、src/renderer_vk.cpp。宿主 backend/src/core/Runtime.{h,cpp}、FramePipeline.cpp 和 integration/BgfxRenderBackend.cpp，验收后同步产品快照。

- [ ] 增加零尺寸、不可读交换链、staging 创建失败、GL 读回故障、取消、关窗与后端退出用例。检查结果回调恰好一次，失败结果无像素，成功路径的像素和大小正确。
- [ ] 每个已知早退立即通知请求失败。用请求 ID 和窗口 generation 处理取消及迟到回调，成功截图回调保持兼容。任何已提交的读回内存在 GPU 或渲染线程终止使用后才释放。此改动可单独交付。
- [ ] 独立迁移交互截图入口，通过现有渲染调度提交，完成结果送回 Qt 线程，去掉 UI 为截图额外循环推帧的路径。保留既有同步返回 QImage 的契约。Qt 主线程正常推帧本身的阻塞另作测量，异步截图的验收范围是截图自身引起的等待。
- [ ] 复测慢回读时 Qt 定时器和窗口交互，测试请求取消、窗口关闭、返回方向和裁剪，复跑既有 offscreen、深度与拾取用例。

## 5. 只限频重复故障日志

位置　BGFX src/renderer_gl.cpp，宿主 backend/src/core/RuntimeLogging.{h,cpp}、Runtime.cpp 和 backend/tests/runtime_logging_tests.cpp。

- [ ] 对窗口 A 注入同一错误 120 帧，再解除错误。中间穿插 B 的不同错误，记录首错、反复处置和恢复，保存产品控制台采集结果。
- [ ] 首错、首次处置、状态变化和最终恢复即时输出。重复处置按 fault、操作和窗口 generation 汇总次数、首末帧。渲染状态和截图、读回终态通知仍逐次更新。
- [ ] 扩充 mxr_bgfx_runtime_logging。断言唯一前缀、故障关联、窗口隔离、重复消息有界和恢复可见。产品混合日志复测 OSG、Qt 和业务消息筛选，保留历史和原始错误正文。

## 6. EGL 窗口隔离前置修补

位置　src/glcontext_egl.cpp 的 make-current、swap interval、swap 状态返回，src/renderer_gl.cpp 的视图提交及呈现决策，宿主 Runtime 的窗口级通知。用 tools/mxrender-egl-tests 的现有双窗口夹具验收。

- [ ] 先把现有故障计数注入扩为五帧，另加仅 A 的离屏 FBO 故障、同帧无关 blit、单独 swap interval 失败。确认旧策略下第四到第六帧的窗口行为，记录 B 的像素和现有整体丢帧原因。
- [ ] 普通 GL 绘制错误只令对应窗口当帧无效，跨帧计数用于诊断。区分 make-current、设置交换间隔和 swap 的结果；已成功绑定且目标可用时，交换间隔失败按单独操作处置。窗口 surface 失效只处置其窗口，确认 context 丢失才退休整个后端。
- [ ] 对已知目标及已知纹理输入缩小故障传播。独立视图继续提交，受影响的目标和其实际消费者跳过。把整帧回退留给仍无法确定安全状态的情形。调整旧的“B 也丢帧”断言，检查 A、B 的 present 及有效像素。更细的深度、层和 mip 内容恢复可以单独交付。
- [ ] 通过五帧故障撤除后恢复、独立 B 逐帧呈现、局部日志关联、GL 严格模式和真实或模拟 context 丢失测试，再进入产品联合验收。

## 7. 联合验收与打包

- [ ] 跨上一轮政策的门槛。A 普通 GL 错误连续五帧，第六帧撤掉时自动恢复，B 逐帧呈现。A 的离屏目标失败时，独立 B 继续呈现；真正依赖无效输出的消费者被拦截。单独注入 eglSwapInterval 失败，验证已成功切换的 context 可继续绘制。EGL context 丢失仍走受控后端恢复。
- [ ] 截图与读回始终有明确终态。Vulkan 分别验证创建、提交、设备丢失和窗口重建。运行时日志、原有 Query/FBO/VAO、MSAA、Qt OpenGL/Vulkan、Windows WGL 和 D3D11 回归通过。严格模式使用相同注入输入。
- [ ] 用实装 Conan Debug 和 Release 分别运行现有 EGL 入口 tools/mxrender-egl-tests/run.sh <已安装包前缀> --recovery，追加本计划新增的用例。实际 Qt 产品分别链接两包验收。记录 revision、驱动、测试结果、B 的性能数据、未覆盖的平台和启用的兼容同步后备。

## 验收记录

- Conan Debug 和 Release 安装包各通过 57 项 EGL、14 项 Vulkan 故障用例及 7 项 Vulkan WSI 用例。WSI 用例使用 Khronos 验证层，支持呈现 fence 时窗口 A 重建期间没有调用整设备等待，B 在各用例均呈现 12 帧。
- Qt 产品分别链接两个安装包通过持续故障、独立窗口穿插故障、交换间隔失败以及 Vulkan 截图和 resize。A 连续失败 120 帧后在第 121 帧恢复。纯 A 故障期间 B 每帧呈现，首错、重复汇总和恢复共享 fault 编号。
- Windows MSVC x64 Release 通过 WGL、D3D11、Vulkan。WGL 和 Vulkan 双窗通过 resize 后截图尺寸和像素校验。
- 真机设备重置、Wayland 与跨物理显示器移动未覆盖。设备丢失由注入验证。最终关闭仍需等待从未报告完成或设备丢失的呈现 fence。
