# V2-C 至 V2-E 交付核对

本轮使用独立 Release 暂存目录 `build/v2-e-package`。测试用例分别创建临时配置和工作区。正式发布目录未覆盖。下列日志、截图和视频路径相对于本机仓库，均位于不提交的 `build/` 下。

## 最短体验路径

1. 打开一张图像，把两个同名锐化程序和一次去网格放入程序容器。点击「预览整条流程」，逐行取消、恢复勾选。勾选「旁路全部」后核对原图，取消旁路后核对原顺序。关掉某一行，保存工作区再打开，应保留该行的参数和状态。联合预览的「显示效果」只在本次预览中生效。
2. 在「窗口」里打开「图像收纳」。收纳两张图，选中两者点「对比」，试用分割线与 Blink。双击卡片唤回文档，检查历史与快照、直方图与像素探针。
3. 在「图层与蒙版」添加调整层，尝试盘面蒙版、手动羽化、画笔修补。右键图层组，在「成员可见性」中逐项切换。修改不透明度后分别查看原图和合成结果。
4. 在太阳脚本编辑代表帧，使用「用于序列」传回配方。检查曲线、细节、上色的顺序和每层的开关，再预览动态效果。对于按行对应的外部序列，清单顺序应与筛帧后的实际输入相符，动态预览使用完整序列。
5. 在「结果缓存管理」双击某个可继续任务，检查窗口标题中的任务目录名。右键「继续上次」可仅恢复参数、按当前参数复用阶段或复制断点到其他磁盘。复制时校验图像 SHA-256，保留源断点。最后的流式输出总是从第一帧编码。

## 代码入口

| 范围 | 主要实现 |
|---|---|
| 程序与脚本效果开关 | [程序容器](../../desktop/containers.cpp)、[执行步骤](../../desktop/script_workflow.cpp)、[太阳面板](../../desktop/solar_script_panel.cpp)、[联合预览](../../desktop/preview_window.cpp)、[工作台](../../desktop/workspace.cpp) |
| V2-C | [图像收纳](../../desktop/image_tray_dock.cpp)、[缩略图调度](../../desktop/thumbnail_scheduler.cpp)、[对比](../../desktop/compare_view.cpp)、[历史](../../desktop/history_dock.cpp)、[像素检查](../../desktop/histogram_inspector_dock.cpp)、[工作区](../../desktop/workspace_session.cpp) |
| V2-D | [浮点合成](../../app/layer_compose.cpp)、[预览服务](../../app/preview_service.cpp)、[图层状态](../../desktop/layer_stack.cpp)、[面板和蒙版](../../desktop/layers_dock.cpp)、[画布](../../desktop/image_view.cpp)、[处理窗口](../../desktop/process_window.cpp)、[结果](../../desktop/workspace_results.cpp) |
| V2-E | [配方](../../desktop/layer_preset.cpp)、[序列编排](../../desktop/solar_layer_plan.cpp)、[任务执行](../../desktop/process_job.cpp)、[断点](../../desktop/solar_checkpoint.cpp)、[清理保护](../../desktop/result_cache.cpp)、[逐帧处理](../../app/image_worker.cpp)、[编码验证](../../engines/solar/src/video.cpp)、[计算调度](../../rust/crates/pp-compute/src/sharpen.rs)、[FFI](../../rust/crates/pp-ffi/src/sharpen.rs) |
| 回归 | [工作台](../../tests/studio_checks.cpp)、[交互](../../tests/desktop_interactions.cpp)、[协议和导出](../../tests/preview_service.cpp)、[GPU 一致性](../../rust/crates/pp-compute/tests/layer_blend.rs) |

## 验证记录

| 项目 | 实测 | 本地证据 |
|---|---|---|
| V2-C / V2-D 阶段回归 | 65/65、70/70 | `v2-c-3.log`、`v2-d-green.log` |
| 最终 Release CTest | 默认 Auto 70/70，39.78 秒。强制 CPU 70/70，34.33 秒。两轮无跳过 | `v2-e-complete.log`、`v2-e-cpu.log` |
| Rust Release | 30 项全通过，包括对照和显式运行的基准。9 种混合的最大绝对误差 2.021 × 10⁻⁵，最大 MAE 2.573 × 10⁻⁸ | `v2-rust-locked-final.log` |
| 暂存包 | `PlanetProcessing.exe --smoke` 退出码 0 | `v2-e-package/` |
| 界面 | 100% 缩放的合成测试素材截图，另有 150% 缩放交互回归 | `v2-demo/effect-switches.png`、`v2-demo/tray.png`、`v2-demo/layers.png` |

- 同一图层清单导出浮点 FITS 和 16 位 TIFF。测试比较尺寸、通道数和全部通道的线性值，TIFF 限幅后误差小于一个量化单位。分别检查开启和关闭显示 STF 的配置。
- AS_P60 (1) 原始 697 张 TIFF 只读。隔离清单测试了盘面蒙版、小波、渐变上色和 MP4 编码。完整输出为 2032 × 2032、100 fps、6.97 秒，耗时约 439.62 秒。FFprobe 解码得到 697 帧。该次使用所有原图，未套用此前人工保留 676 帧的选择。第 385 帧有重影，使用相邻盘面插值，不修复原片。见 `v2-697-retry/timings.txt` 和成片旁的 `estimated-disks.json`。暂存版另用包含异常帧的 4 张原片和 12 帧并发负载验证。
- `pp_image --serve` 读取上述素材，最长边 160 像素、自动 STF、4 个 OpenMP 线程。48 次未命中 P95 为 53.62 ms，96 次命中 P95 为 40.84 ms，另 96 次并发编码时命中 P95 为 41.22 ms。数据为发送请求到解析响应的耗时，未测 Qt 实际上屏时间。日志 `v2-e-latency.log`。
- RTX 3080 Laptop GPU，Vulkan。独立盘面混合基准在 2024² 下 CPU/GPU 中位数为 18.994/17.586 ms，3072² 下为 40.864/40.673 ms。两者差距很小，Auto 对无盘面混合使用 CPU，带盘面的兼容混合从 3072² 起尝试 GPU。日志 `v2-blend-bench.log`。

## 仍需留意

- 多屏拔插、运行中跨物理显示器拖放、真实用户滚动到画面呈现的延迟及整段编码峰值内存尚未实机量测。
- 组内显隐可直接调整，深层结构编辑仍需解除编组。大型图层合成传给仅支持文件路径的工具时，生成快照可能暂时阻塞操作。
- 验证过隔离目录下的写入失败、重新打开脚本和恢复、断点复制及引用保护。没有填满用户磁盘或删除用户历史断点。
