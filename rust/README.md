# PlanetProcessing Rust 工作区

R1-A 将锐化库静态链接到 `pp_image.exe`，R1-B 增加流式去自转合成和单图后处理。Qt6 桌面和其他可执行程序继续由 CMake 构建。

- `pp-core` 提供行优先、逐像素交错的浮点图像，原生 SER 和 FITS 主图，常用位图编解码，以及区域平均降采样和显示 STF。
- `pp-compute` 用 Rayon 处理 CPU 计算，并按需初始化 wgpu。Windows 枚举 DX12 和 Vulkan 适配器。缺少可用设备或 GPU 操作失败时返回 CPU 结果。
- `pp-ffi` 提供 MSVC 静态库以及 `crates/pp-ffi/include/pp_ffi.h`。C 调用方使用零结尾的 UTF-8 路径和自行分配的输出结构。

锐化覆盖双尺度和六层 À Trous 小波、RWV 预设、Richardson–Lucy、自适应或固定增益和经典 USM，以及分块频域 Wiener。通用盘缘保护接收应用定位出的椭圆，支持自动拟合、手动参数以及去自转记录的旧版亮度保护。

在 Windows x64 上使用 `stable-x86_64-pc-windows-msvc` 和 VS2022 的 C++ 工具链。进入本目录后运行：

```powershell
cargo test --workspace -- --nocapture
cargo build --release -p pp-ffi
```

MSVC 调用方链接 `target/release/pp_ffi.lib`。可用 `cargo rustc --release -p pp-ffi -- --print=native-static-libs` 查询附加链接参数。输出中的 `windows.0.52.0.lib` 由 Cargo 依赖 `windows_x86_64_msvc` 提供，位于该依赖的 `lib` 目录。

设置 `PP_COMPUTE_BACKEND=auto|cpu|gpu` 可指定后端偏好。Rust 调用也可以传入 `ComputePolicy::Gpu(Some(index))`，索引对应适配器枚举。验证着色器输出量化前的浮点显示值，用于比较 CPU 和 GPU；实际使用的后端会随结果返回。

在工作台选择「帮助 → 本机性能与自动加速」或运行 `pp_image.exe --calibrate-compute`。可加 `--force` 重新计时。内核测试在 512 和 2048 像素见方的单色合成图上运行小波、USM、Wiener、10 次 RL 和 4 帧去自转，取 3 次中位数。样本逐像素差值须低于 0.002。预计含启动开销的 GPU 时间低于 CPU 的 90% 时自动模式优先使用 GPU。未完成校准时使用内置策略。空间滤波保留单独的尺寸策略。

性能记录保存在 `%LOCALAPPDATA%\PlanetProcessing\compute\performance.tsv`。设置 `PP_COMPUTE_CACHE` 可隔离测试目录。CPU、Rayon 线程数、显卡或驱动信息变化时重新校准。打开 `PP_COMPUTE_LOG=1` 可在 worker 的标准错误流查看实际后端或回退原因。太阳筛帧和配准的图像预读属于 C++ 路径，可设置 `PP_SOLAR_PREFETCH=0` 比较关闭预读时的耗时。

流式去自转逐帧读入数据，在参考帧上合成，保留 FITS 时间与定标记录。GPU 按投影区保存分子和权重，其间只上传当前帧。参考帧裁剪边界的天空背景使用双精度定位。显卡执行出错，或投影落在单精度无法可靠判定的传感器裁剪边界时，会重新读取输入并按原顺序在 CPU 上累加。

单图滤波包括 5×5 卷积、高斯、中值、脉冲、双边与色度降噪。色调曲线、各类拉伸、白平衡与背景中和、背景平面和 RGB 微调使用 Rayon CPU。CLI 的 `denoise` 是中值滤波入口，`bilateral` 接受整数 `radius`、空间 `sigma` 和亮度差 `range`。

`PP_CPP_WORKER` 指向本次构建的 worker，`PP_CPP_REFERENCE_WORKER` 指向用 `-DPP_RUST_SHARPEN=OFF` 构建的 C++ 对照 worker。设置 `PP_REQUIRE_GPU=1` 可使没有实际运行 GPU 的对照测试失败。显式运行 2048×2048 耗时测试：

```powershell
cargo test --locked --release -p pp-compute --test sharpen sharpen_benchmark -- --ignored --nocapture
cargo test --locked --release -p pp-compute --test r1b derotation_benchmark -- --ignored --nocapture
```

用 `PP_CPP_WORKER` 指定当前构建的 `pp_image.exe`，可运行实拍 TIFF 及合成 FITS/SER 的 C++ 对照测试。未指定时会尝试使用仓库的 `build/bin/pp_image.exe`。

SER 默认沿用现有 C++ 的端序约定，亦可显式选择 SER v3 规范原文的像素端序标志。原始 UTC 按 SER 的公元 1 年纪元保存，提供到 Windows FILETIME 的转换。读取操作各自打开文件，返回时释放句柄。FITS 保留到 END 为止的 80 字节卡片。PNG/TIFF 支持 8 位和 16 位每通道导出。标准 BMP/JPEG 走 8 位导出。
