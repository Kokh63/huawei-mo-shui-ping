# 3.98Inch-ESP32C3-EPD

适用于华为 nova14/15 墨水屏手机壳的电子相册/日历

基于 **ESP32-C3 和 3.98 英寸四色墨水屏（768×552，黑／白／黄／红）** 的墨水屏手机壳。设备通过内置 HTTP 网页管理；当前固件源码包含照片上传、周期任务、GPIO 按键唤醒和深睡流程，尚未编译或上板验证。

---

## 实物照片

<table>
  <tr>
    <td align="center"><img src="docs/device-calendar.webp" width="440" alt="装进华为 nova 手机壳的日历页"><br><sub></sub></td>
    <td align="center"><img src="docs/device-stand.webp" width="220" alt="结构件支架形态的相框模式"><br><sub></sub></td>
  </tr>
</table>

## 功能

- **两种显示模式**：日历 / 相框；日历显示日期、月历和天气
- **照片相册**：768×552 四色画面，可选逐像素 16 档彩色灰阶，默认关闭。共有 4 个照片槽位，每槽双 bank 写入，上传中断电不破坏已显示的照片
- **HTTP 网页管理**：设备提供网页和二进制命令帧 API；支持显示模式/方向、照片槽上传、间隔设置、Wi-Fi、时区、今日计划、天气位置与和风天气配置
- **网页配网**：无已保存 Wi-Fi 时创建开放 SoftAP `EPD-Calendar-Setup`，连接后访问 `http://192.168.4.1`；STA 成功连接后临时 AP 关闭
- **自动任务与低功耗**：相框自动切图默认 30 分钟（可设 1 分钟–24 小时，0 关闭）；日历天气更新默认 30 分钟（可设 1 分钟–24 小时）；无操作默认 5 分钟后深睡（可设 1 分钟–24 小时），由 GPIO1 按键或下一项计划定时唤醒
- **按键和状态灯**：GPIO1 低有效，单击唤醒/重置空闲计时，相框双击切图；GPIO8 低电平点亮，醒着亮、深睡熄灭
- **本地时钟**：保留 SNTP 校时，首次校时及较大校正后保存 UTC 时间，通电期间每 30 分钟更新 Flash。离线启动时从最近保存点继续计时，完全断电的时长需要联网校正
- **网络功能**：每次 Wi-Fi 获得 IP 立即向阿里云 `ntp.aliyun.com` 发起 SNTP 校时，腾讯 `ntp.tencent.com` 作为备用。和风天气独立更新
- **今日计划**：最多 30 字节 UTF-8 文本，通过 HTTP 网页设置并持久化
- **旋转与刷新策略**：0/90/180/270° 软件旋转。普通自动全屏刷新最短间隔 15 分钟；相册切图和天气周期事件按各自配置工作。待处理请求合并，切换模式、照片或设置时可在波形之间跳过旧画面的剩余刷新
- **内置字库与画布**：固件内自带点阵字库和手写画布渲染，无外部图形库依赖
- **串口测试图样**：不接手机也能通过 USB 串口输入 `1`~`9`、`i`、`A`/`B` 等字符输出自检图样

## 硬件

| 项目 | 说明 |
| --- | --- |
| MCU | ESP32-C3，内置 4 MB Flash，控制台走 USB-Serial/JTAG |
| 屏幕 | 3.98 英寸四色墨水屏，可见区 768×552；驱动采用 MoInk A0 的逐行窗口和半屏隔行寻址 |
| FPC / PCB | [立创开源硬件：3.98 寸四色墨水屏日历相框](https://oshwhub.com/an_ye/project_wgvyuprv) |
| 结构件 | [MakerWorld：4 寸彩色墨水屏日历相框·华为](https://makerworld.com.cn/zh/models/3014683-4cun-cai-se-mo-shui-ping-ri-li-xiang-kuang-hua-wei#profileId-3541528) |

接线参考：[ESP32-C3 与墨水屏接线图](docs/wiring.md)。
硬件原理图：[原理图.png](原理图.png)。


## 目录结构

```
main/
├── main.c              启动流程、任务编排、串口诊断
├── epd_config.h        屏幕几何、引脚、颜色码、时序参数
├── epd_panel.c/.h      MoInk A0 面板驱动、条带渲染与刷新流程
├── app/                刷新策略、刷新队列、应用状态
├── display/            驱动封装、软件旋转、手写画布、点阵字库
├── web_server.c        HTTP 管理页与命令帧 API
├── ble/                可复用命令帧/照片上传逻辑；当前不构建 GATT 服务
├── net/                Wi-Fi、配网、SNTP、天气
├── storage/            NVS 配置存储、照片分区双 bank 存储
├── ui/                 日历 / 相框渲染
└── test_patterns.c     串口触发的面板自检图样
docs/                   HTTP 迁移交接、命令帧规范（中文）+ 实物照片
android/                旧版 BLE 墨屏相册 App 源码（当前固件已关闭 BLE）
tools/                  照片量化、面板测量与校准脚本；字体子集生成（tools/font）
partitions.csv          nvs / phy_init / factory / photos / fonts / photo_extra + 备用
```

## 构建与烧录

使用 **ESP-IDF 6.0.2**。组件管理器按 `main/idf_component.yml` 解析 cJSON 依赖。打开 ESP-IDF 终端，在仓库根目录运行以下命令，将 `PORT` 替换为实际串口。

```sh
idf.py build
idf.py -p PORT flash
```

`sdkconfig.defaults` 设置了 ESP32-C3、4 MB Flash、自定义分区表并关闭 Bluetooth。首次升级到支持 1×1 彩色灰阶的版本时，使用上面的完整烧录命令，以写入新增 `photo_extra` 的分区表。原有 NVS、照片槽位和字库地址保持兼容。

## 字库

`idf.py flash` 会将仓库自带的 `tools/font/fonts.bin` 写入 `fonts` 分区（`0x270000`）。字库覆盖 `charactor_list.txt` 中的常用汉字，以及标点、数字和字母。修改字库后可重新生成，需安装 `fonttools` 和 `pillow`。

    cd tools/font
    python -m pip install fonttools pillow
    python gen_font.py

生成后回到仓库根目录重新构建和烧录。字库缺失时固件仍可启动，缺失字形会显示为空白。

## Android 客户端

Android 源码仍在 [android/](android/)，但当前固件已关闭 BLE，因此旧 App 暂不能连接新固件。网页支持照片居中裁剪、四色转换与上传；旧 App 最低系统版本为 Android 9。

网页可配置和风天气 API Host、API Key、位置及时区。可在[和风天气开发服务控制台](https://console.qweather.com/)查看 API Host 并创建 API Key。

网页入口在设备连接的 Wi-Fi 网络中通过串口日志显示的 IP 访问；首次无凭据时连接 `EPD-Calendar-Setup` 并访问 `http://192.168.4.1`。当前网页内置 `Asia/Shanghai` 默认时区及基础设置入口。

## HTTP 管理接口（当前）

- `GET /`：返回嵌入式管理网页。
- `POST /api/command`：请求体为一条完整二进制命令帧，响应为同协议响应帧。帧格式及命令参数见[命令帧文档](docs/ble_protocol.md)。

- 命令接口目前复用原 BLE 二进制帧处理逻辑；网页以 768 字节分片上传四色 2bpp 图片，默认按当前方向居中裁剪并进行 Floyd–Steinberg 量化。自动任务、深睡和照片上传均尚未编译或上板验证。
- [交接文档](docs/ble_handover.md)记录当前迁移进度、软 AP 行为和后续待办。

## 注意事项

- 当前为未加密、无登录的 HTTP，首次配网 SoftAP 也开放；Wi-Fi 密码、天气 Key 和控制命令均会明文传输。只在可信环境使用，不要连接不可信局域网或将端口转发到公网。
- 普通照片为 105984 字节的四色数据，1×1 彩色灰阶照片为 211968 字节的配方索引，兼容 13248 字节的旧版 4×4 配方索引。固件提交前执行 Flash 回读和 CRC32 校验。
