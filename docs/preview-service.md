# 预览进程协议

启动 `pp_image --serve` 后，向 stdin 写入 UTF-8 JSON，每条消息以换行结尾。stdout 返回带原请求 `id` 的单行 JSON。诊断信息写入 stderr。并行发送请求时按 `id` 匹配响应。每个进行中的请求使用唯一的字符串或整数 `id`。关闭 stdin 后，进程会处理完已接收的请求再退出。

## 预览

```json
{"id":"p1","op":"preview","path":"E:/images/moon.fits","frame":0,"steps":[{"id":"wavelet","values":{"hfGain":70}}],"roi":[320,240,400,250],"padding":64,"stf_midtones":0.4}
```

- `frame` 从 0 开始，默认 0。省略 `steps` 或传入空数组即可查看原图。步骤沿用导出流程的 `id` 和 `values`。
- `roi` 是结果全图上的零基坐标 `[x,y,width,height]`，必须完全位于图内。需要全图的步骤先运行，后续可局部运行的滤镜使用裁块及其 `padding`，默认 64 像素。输出裁回精确的 ROI。较小的边距可能使反卷积等滤镜的边缘预览与全图结果略有差异。
- `native: true` 输出原尺寸，默认按比例缩小到 1400×1000 以内。`stf_shadows`、`stf_midtones`、`stf_highlights` 默认分别为 0、0.5、1。STF 只影响降采样后的显示转换。
- `stf_auto: true` 从处理后的浮点图估算拉伸。响应中的 `stf_shadows`、`stf_midtones` 和 `stf_highlights` 是该次预览实际使用的值，可传回服务复用同一拉伸。
- `raw_sequence: true` 让 FITS 图像序列的预览和像素查询返回原始 Bayer 通道。响应中的 `source_channels` 表示素材的原始通道数。
- 成功响应含 `image_base64` 和 `format: "bmp"`。解码 Base64 即得位图。`width` 和 `height` 是浮点结果的尺寸，`preview_width` 和 `preview_height` 是位图尺寸，`full_width` 和 `full_height` 是裁取 ROI 之前的结果尺寸。诊断字段 `source_cache_hit` 与 `reused_steps` 分别记录源帧和步骤命中情况。`display_cache_hit` 表示复用了已编码的位图。每个常驻会话为这类结果预留最多 32 MiB 的缓存预算。匹配条件包括源文件签名、帧、有效步骤、ROI、尺寸和 STF。包含独立统计、图层清单或依赖未知的处理链时不复用显示结果。

`{"id":"cancel-p1","op":"cancel","target":"p1"}` 会尝试取消请求。确认响应中的 `cancelled: true` 表示目标仍在队列中或运行中。原请求随后返回 `{"id":"p1","ok":false,"cancelled":true}`。已发出的响应仍可由调用方按 `id` 丢弃。运行中的旧计算会在下一处取消检查停止。

## 查询原始像素或 FITS 头

```json
{"id":"r1","op":"inspect","path":"E:/images/moon.fits","kind":"pixel","x":100,"y":200,"radius":2}
{"id":"h1","op":"inspect","path":"E:/images/moon.fits","kind":"fits-header"}
```

- `pixel` 返回 `linear` 原始线性浮点值与 `adu16` 等效整数值，两者均含 `r`、`g`、`b`、`l`。半径为 0 时读取一个像素。正半径对图内方形邻域求平均，返回实际的 `samples` 和 `region`。单色图的四个读数相同，RGB 的 `l` 是线性亮度。等效 ADU 按 `round(clamp(value, 0, 1) * 65535)` 计算。
- `fits-header` 只读取选定 FITS 的主头。响应的 `cards` 按原顺序保留每张卡的 80 字符，包括自定义关键字、重复的 COMMENT/HISTORY 和 END 卡。
- 所有正常结果均带 `ok: true`。请求错误返回 `ok: false` 和 `error`。无法解析的请求使用空 `id`。

也可单次运行查询。原有 `pp_image preview input output ...` 入口继续可用。

```powershell
pp_image inspect E:/images/moon.fits pixel x 100 y 200 radius 2
pp_image inspect E:/images/moon.fits fits-header
```

## 收纳与浮点图层

普通预览和图层预览都接受正整数 `max_size`，约束预览位图的最长边，不放大小图。`native=true` 优先。像素查询在邻域足够且亮度方差非零时返回 `snr`，其余情况返回 null。

```json
{"id":"layer1","op":"compose_layers","manifest":{"version":1,"layers":[{"id":"bg","kind":"pixel","imagePath":"E:/images/sun.fits"},{"id":"detail","kind":"adjustment","step":{"id":"wavelet","values":{"hfGain":40}},"opacity":0.65,"mask":{"kind":"disk","space":"disk","feather":12}}]},"max_size":800,"stf_auto":true}
```

数组从底层排到顶层。`visible=false` 跳过此层。与原预览相同，ROI、STF 和缩略图仅在输出显示时使用。结果增加 `composition_key`、`reused_layers`、`quality` 和 `geometry`。像素检查可附带同一份清单，默认使用可见合成，`scope=base` 查询源，`scope=current` 搭配 `layerId` 查询像素图层或到指定调整层为止的结果。独立合成使用 `pp_image compose-layers manifest.json output.fits`，文件清单内的路径可相对于清单目录。输出后缀也支持 TIFF、PNG 和 JPEG。STF、蒙版检查视图和透明棋盘均不参与导出。