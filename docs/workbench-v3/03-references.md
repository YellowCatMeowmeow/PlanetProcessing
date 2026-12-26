# 参考软件、界面与设计取舍

[返回总案](../workbench-v3.md)　｜　2026-12-12

下面按使用时要解决的问题归类。第一列链接指向项目文档、作者说明或明确标注的第三方教程。中间列是公开资料能支持的观察，右列是 PlanetProcessing 的设计建议。这次做了资料与仓库核对，未安装这些软件横向跑分，也不对算法优劣作排名。

## 一段视频里，哪些地方值得放大看

| 参考 | 观察 | 本项目可以怎样用 |
| --- | --- | --- |
| [Siril 曲线交互手册](https://siril.readthedocs.io/en/stable/Plot.html) | 可从登记后的序列指标图打开图像或排除对应帧 | 将可点击的数据点接入太阳复核、帧质量页和播放头。借用交互，换成盘心、亮度、清晰度等日面指标 |
| [SER Viewer 项目说明](https://github.com/kiyo-astro/ser-viewer) | 一组入点、出点限制回放和导出，提供分通道直方图及剪切占比 | 预览区间可直接用于试片。完整导出单独标明范围。焦点快捷键与当前方括号跳转兼容 |
| [AutoStakkert! 作者指南](https://www.autostakkert.com/wp/guides/) | 多点对齐及 AP 尺寸都会影响太阳、月面和行星叠加 | 从“有多少个点”推进到“哪些区域没覆盖、实际有多少帧参与”。保留自动与手工编辑 |
| [PlanetarySystemStacker 发布记录](https://github.com/Rolf-Hempel/PlanetarySystemStacker/releases) | 后处理包含多个处理版本、自动及手工 RGB 对齐 | 参数快照带命名和字段差异。对齐结果要能返回微调，复用当前 RGB 交接入口 |
| [AstroSharper 项目说明](https://github.com/joergs-git/AstroSharper) | 录像与已叠加图使用同一后处理入口，支持监看文件夹和自动化 | 让脚本从现有叠加图继续。监看任务先显示配方、输入完整性与输出位置，再决定是否自动执行 |

## 太阳和行星细节怎样评估

| 参考 | 观察 | 本项目可以怎样用 |
| --- | --- | --- |
| [ImPPG 作者教程](https://greatattractor.github.io/imppg/tutorial/tutorial_en.html) | 用曲线检查反卷积效果，提供自适应反锐化，以及日面高亮附近的振铃处理示例 | 同时检查暗部、日面和盘缘。明确区分显示 STF 与实际曲线，太阳脚本保留曲线在锐化前的固定顺序 |
| [SolarFinish 项目说明](https://github.com/GregAlt/SolarFinish) | 以全日轮为输入，按径向特征处理日面及日珥反差 | 尝试径向亮度校正和分区配方。局部日面与盘外区域允许用户指定范围 |
| [AstroSurface 局部处理手册](https://astrosurface.com/manuels/localprocessing.pdf) | 局部锐化有尺度选择，过细的尺度可能加重噪声 | 在当前锐化设置旁加盘缘和暗背景检查位置，提供原图、效果、去除细节三态查看 |
| [RegiStax 与 waveSharp 作者站](https://www.astronomie.be/registax/index.html) | waveSharp 延续 RegiStax 小波处理方向，站点也记录联动参数和边缘问题 | 让各尺度可独立或成组调整并复用原预设，同时检查波纹和过冲，避免再加一套重复小波程序 |
| [LuckyStackWorker 发布说明](https://github.com/wkasteleijn/luckystackworker/releases) | 载入、叠加或去自转后可选择是否自动应用处理配置 | 显示将要套用的命名配方。自动应用只在用户为对应分组明确开启后生效 |
| [SunPy 太阳表面随时间传播](https://docs.sunpy.org/en/stable/generated/api/sunpy.coordinates.propagate_with_solar_surface.html) 与 [差异自转模型](https://docs.sunpy.org/en/stable/generated/api/sunpy.sun.models.differential_rotation.html) | 为表面坐标按观测时间及模型应用差异自转提供数值参照 | 先实现局部纹理跟踪，再把物理模型作为可选模式，与已知坐标交叉验证。离盘结构单独处理 |

## 月面拼图与行星几何

| 参考 | 观察 | 本项目可以怎样用 |
| --- | --- | --- |
| [MoonPanoramaMaker 作者发布记录](https://github.com/Rolf-Hempel/MoonPanoramaMaker/releases) | 采集端使用分块布局与已拍标记，同一区域可重复拍摄 | 将采集时的块号带到后期。一格可保留多个候选叠加图，区分未拍、已拍、定位失败和已融合 |
| [Hugin 双图控制点编辑](https://hugin.sourceforge.io/docs/manual/Hugin_Panorama_Editor_window.html) 与 [包含、排除蒙版](https://hugin.sourceforge.io/docs/manual/Hugin_Mask_tab.html) | 控制点按图像对编辑，蒙版约束接缝取舍 | 点接缝进入两块局部闪烁，允许人工对点或保护关键月坑。模型由天文素材决定 |
| [PlanetMapper 图形界面](https://planetmapper.readthedocs.io/en/latest/user_interface.html) | 读取 FITS 信息并允许手工修正，轮廓拟合支持微移和调整操作步长 | 将 UTC、镜像、盘心和极轴方向放在同一幅叠图旁。操作后提供轮廓残差和输入来源 |
| [WinJUPOS 去自转实例，BBC Sky at Night 第三方教程](https://www.skyatnightmagazine.com/astrophotography/astrophoto-tips/use-winjupos-derotate-planetary-images) | 合成前逐图核对观测时间、轮廓及方向，保存测量结果 | 同一张逐图清单打开几何修正、权重和投影后残差。沿用现有测量与校正格式，不承诺读写 IMS |

## 工作台组织

| 参考 | 观察 | 本项目可以怎样用 |
| --- | --- | --- |
| [N.I.N.A. Imaging 界面说明](https://nighttime-imaging.eu/docs/develop/site/tabs/imaging.html) | 标题拖动重组窗口，顶部切换可见工具 | 沿用已有停靠与浮窗。复核、拼接、精修提供不同面板起点，允许锁定一块并继续使用自由桌面 |
| [PixInsight 实时预览，第三方教学](https://pixinsight.com.ar/en/video/pixinsight-real-time-preview-172.html) | 预览跟随处理参数，可以在整图与局部预览之间选择 | 同一检查位置跨步骤和档位复用，明确显示正在预览哪张图、哪一阶段和什么分辨率 |

## 已有能力与扩展位置

| 已在本机工作台实现 | 下一步的差异 |
| --- | --- |
| [质量图的排名、时间顺序和指针选帧](../../desktop/quality_review.cpp) | 太阳时间轴补充多条诊断、时间缺口和成片对应位置 |
| [异常帧邻帧检查](../../desktop/solar_review.cpp) 和 [手动筛选](../../desktop/solar_frame_list.cpp) | 在主画布连续复核，按片段预览，保留跨视图选择和位置 |
| [多比例结果的两档对照与覆盖图](../../desktop/workspace_results.cpp) | 多个固定观察区横向对照，配合临时统一锐化 |
| [频谱点选与共轭峰处理入口](../../desktop/process_window.cpp) | 多峰列表、逐项旁路、跨帧一致性与残差查看 |
| [多图去自转](../../app/planet_disk.cpp) 和 [权重表](../../desktop/derotation_frames.cpp) | 逐图拟合修正和输出像素的具体来源。月面分块拼接需要独立定位与融合逻辑 |
| [程序堆栈开关](../../desktop/effect_controls.cpp)、[参数 A/B](../../desktop/parameter_compare.cpp) 和 [时间空间预估](../../desktop/solar_estimate.cpp) | 参数差异、局部复制、片段级成本与预览执行范围 |
| [可编辑工具栏](../../desktop/workbench_toolbar.cpp) 和 [混合布局](../../desktop/workspace_layout.cpp) | 让操作跟随画布对象，提供适合单屏、双屏的布局起点，保留用户自定义顺序 |
