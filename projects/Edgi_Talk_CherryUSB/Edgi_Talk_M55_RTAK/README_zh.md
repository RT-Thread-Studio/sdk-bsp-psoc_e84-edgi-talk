# Edgi-Talk E84 · RT-AK 快速上手

[English](README.md)

本目录是 **Edgi-Talk SDK 1.5.0** 的 M55 基础工程，默认运行 USB 主机和 LED 示例。要测试模型，请按下文用 **RT-AK Studio 0.8.9** 生成带模型、`rtak` 命令和 11 个测试文件的关键词识别工程。

### 在 RT-Thread Studio 中导入

1. 使用带新版 Env（Python 3）的 RT-Thread Studio，在 SDK 管理器安装 Arm GNU 13.3 和 OpenOCD-Infineon 2.0.0。建议将工程放在较短、不含空格的路径。
2. 选「文件 → 导入 → 常规 → 现有项目到工作空间」。导入基础工程时选 SDK 中的本目录，保留原目录结构，取消勾选「将项目复制到工作空间」。也可在基于开发板新建工程时选择 `Edgi_Talk_M55_RTAK`。导入模型工程时选下文生成的单板目录。
3. 构建 Debug，再通过 KitProg3 下载 `Debug/rtthread.hex`。调试符号在 `Debug/rtthread.elf`。此工程只更新 M55，需保留板上配套的 M33 启动固件。

## 1. 选模型

打开 `rt-ak-studio.exe`，首次使用按提示初始化。在[模型工作台](docs/studio/models.jpeg)点「从模型库选择」→「DS-CNN KWS」→「选择交付方式」。换成 MNIST、CIFAR-10 或 VWW 时，先用默认校准数据完成量化。

## 2. 生成工程

① 选「完整示例工程」 → ② 勾选 Edgi-Talk E84 → ③ 选择 `sdk-bsp-psoc_e84-edgi-talk` 根目录 → ④ 在 SDK 外选一个保存目录 → ⑤ 点「生成示例工程」。

![Edgi-Talk E84 完整工程生成步骤](docs/studio/project.svg)

第一次生成的关键词工程保存在 `audio/kws_edgi_project_001/`。点「打开示例工程」，按上面的步骤导入 `projects/edgi_talk_e84/`。0.8.8 生成的工程仍可直接导入 `projects/edgi_talk_uvc_vendor/`，无需改名。

生成的工程自带 RT-Thread 和板级依赖，可单独移动，保留 `.config`、`.project`、`.cproject` 和 `.settings/`。也可在配置好 Arm GNU 的 RT-Thread Env 中运行 `scons -j6`，命令行产物在工程根目录。

<details>
<summary>已有工程，怎么单独导出运行库？</summary>

① 选「独立运行库」 → ② 选 Edgi-Talk E84 → ③ 选保存目录 → ④ 点「导出运行库」。按 `rt_ak_lib/README.md` 接入 `example/` 里的示例。

![Edgi-Talk E84 独立运行库导出步骤](docs/studio/library.svg)

</details>

## 3. 测试文件

1. 把工程或运行库里的 `sdcard/rtak` 文件夹复制到卡根目录。确认有 `rtak/input/audio/kws/yes.wav`。模型已包含在 M55 固件中。
2. 插好卡，打开 KitProg3 USB-UART（115200，8N1）。运行对应示例后，在 `msh />` 输入下方命令。

```sh
rtak file rtak/input/audio/kws
```

看到 `label=Yes score=0.996094` 就识别出了示例录音。串口会打印各阶段耗时（毫秒）。第一次的结果是 `rtak/results/audio/kws_edgi_001/yes.json`，再次运行会新建 `kws_edgi_002/`。图片结果和标注图在 `rtak/results/images/` 下，具体路径见 `output=`。

## 换自己的文件

每个工程运行一个模型。先用 `rtak status` 确认模型和 `input_dir`，再执行 `rtak file <文件或目录> [-o 输出目录]`。指定目录时，只处理该层中扩展名匹配的文件。更换目录不会切换模型。

只测一条录音时，指定文件路径。要把整批结果写到卡上的 `my_results/`，用 `-o` 指定父目录，程序会在其中新建带编号的结果目录。

```sh
rtak file rtak/input/audio/kws/yes.wav
rtak file rtak/input/audio/kws -o my_results
```

路径从 SD 卡根目录算起。绝对路径可写成 `/sdcard/rtak/input/audio/kws`，相对路径请省略 `sdcard/`。只写文件名时，例如 `rtak file yes.wav`，程序会到 `input_dir` 中查找。

| 当前模型 | SD 卡输入目录 | 文件 | 结果 |
| --- | --- | --- | --- |
| MNIST | `rtak/input/images/mnist/` | 黑底白字 BMP | 数字 0–9 |
| CIFAR-10 | `rtak/input/images/cifar10/` | 彩色 BMP | 物体类别 |
| VWW | `rtak/input/images/vww/` | 彩色 BMP | 是否有人 |
| YOLOv8n | `rtak/input/images/yolov8n/` | 彩色 BMP | 检测框、类别、分数 |
| DS-CNN KWS | `rtak/input/audio/kws/` | 单声道 WAV | 英文关键词 |
| ToyCar AD01 | `rtak/input/audio/toycar/` | 单声道 WAV | 重建误差 |
| 自定义目标检测 | `rtak/input/images/<短名>_<哈希前8位>/` | 彩色 BMP | 检测框、类别、分数 |
| 自定义 INT8 张量 | `rtak/input/tensors/<短名>_<哈希前8位>/` | 原始 BIN | 输出数据摘要 |

图片用 24 位无压缩 BMP。录音用 16 kHz 单声道 PCM16 WAV，至少 1 秒，取前 1 秒。YOLOv8n 还支持 `rtak camera start`、`rtak camera status` 和 `rtak camera stop`。

自定义模型的目录名包含 INT8 模型 SHA-256 的前 8 位，请直接使用 `rtak status` 显示的路径。旧卡上的文件可以按模型分到上表目录，也可以指定原文件路径单独测试。目录不存在或没有匹配的文件时，命令会报错退出，不会改扫上级目录。
