# Edgi-Talk E84 · RT-AK quick start

[中文](README_zh.md)

This directory contains the M55 base project for **Edgi-Talk SDK 1.5.0**. It starts the USB host and blinks the LED. To run keyword recognition, follow the steps below to generate a project with **RT-AK Studio 0.8.9**. The project includes the model, the `rtak` command and 11 test files.

### Import into RT-Thread Studio

1. Use RT-Thread Studio with the Python 3 Env. Install Arm GNU 13.3 and OpenOCD-Infineon 2.0.0 from SDK Manager. Use a short path without spaces.
2. Choose **File → Import → General → Existing Projects into Workspace**. For the base project, select this directory inside the SDK and leave **Copy projects into workspace** unchecked to retain access to shared sources. You can also create an `Edgi_Talk_M55_RTAK` board project from the SDK. For model inference, select the generated board directory described below.
3. Build Debug and download `Debug/rtthread.hex` with KitProg3. Debug symbols are in `Debug/rtthread.elf`. This project targets the M55 only. Keep the matching M33 startup firmware on the board.

## 1. Choose a model

Open `rt-ak-studio.exe` and follow the first-run setup. In the [workbench](docs/studio/models.jpeg), select **从模型库选择** → **DS-CNN KWS** → **选择交付方式**. For MNIST, CIFAR-10 or VWW, quantize with the bundled calibration data first.

## 2. Generate a project

① Choose **完整示例工程**. ② Select **Edgi-Talk E84**. ③ Choose the `sdk-bsp-psoc_e84-edgi-talk` root. ④ Choose an output folder outside the SDK. ⑤ Click **生成示例工程**.

![Generate the Edgi-Talk example](docs/studio/project.svg)

The first export goes to `audio/kws_edgi_project_001/`. Click **打开示例工程** and import `projects/edgi_talk_e84/` as described above. For projects generated with 0.8.8, import `projects/edgi_talk_uvc_vendor/` without renaming it.

The project includes RT-Thread and its board dependencies. Keep `.config`, `.project`, `.cproject` and `.settings/` when moving it. You can also run `scons -j6` in RT-Thread Env with Arm GNU configured. Command-line builds write their output to the project root.

<details>
<summary>Already have a project?</summary>

① Choose **独立运行库**. ② Select **Edgi-Talk E84**. ③ Choose an output folder. ④ Click **导出运行库**. Follow `rt_ak_lib/README.md` to integrate the files in `example/`.

![Export the Edgi-Talk library](docs/studio/library.svg)

</details>

## 3. Test the recording

Copy `sdcard/rtak` from the project or library to the card root. Check for `rtak/input/audio/kws/yes.wav`. The M55 firmware contains the model. Insert the card and run the matching example. Open KitProg3 USB-UART at 115200 8N1 and enter the commands at `msh />`.

```sh
rtak file rtak/input/audio/kws
```

Look for `label=Yes score=0.996094` and stage times in milliseconds. The first result is `rtak/results/audio/kws_edgi_001/yes.json`. The next run uses `kws_edgi_002/`. Image results and annotated BMP files go under `rtak/results/images/`. Check `output=` for the exact path.

## Try your own files

Each project runs one model. Check the model and `input_dir` with `rtak status`, then run `rtak file <file or directory> [-o output_directory]`. A directory run processes files with the matching extension at that level only. Changing the directory does not switch models.

The first command tests one recording. The second tests the entire folder and creates a numbered result directory under `my_results/` on the card.

```sh
rtak file rtak/input/audio/kws/yes.wav
rtak file rtak/input/audio/kws -o my_results
```

These paths are relative to the card root. Use `/sdcard/rtak/input/audio/kws` as an absolute path or omit the `sdcard/` prefix for a relative path. A bare filename such as `rtak file yes.wav` uses `input_dir`.

| Model | SD input directory | File | Result |
| --- | --- | --- | --- |
| MNIST | `rtak/input/images/mnist/` | White digit on black, BMP | Digit 0–9 |
| CIFAR-10 | `rtak/input/images/cifar10/` | Color BMP | Object class |
| VWW | `rtak/input/images/vww/` | Color BMP | Person present or absent |
| YOLOv8n | `rtak/input/images/yolov8n/` | Color BMP | Boxes, classes and scores |
| DS-CNN KWS | `rtak/input/audio/kws/` | Mono WAV | English keyword |
| ToyCar AD01 | `rtak/input/audio/toycar/` | Mono WAV | Reconstruction error |
| Custom object detector | `rtak/input/images/<name>_<hash8>/` | Color BMP | Boxes, classes and scores |
| Custom INT8 tensor | `rtak/input/tensors/<name>_<hash8>/` | Raw BIN | Output summary |

Use uncompressed 24-bit BMP images and 16 kHz mono PCM16 WAV recordings of at least one second. Only the first second is read. YOLOv8n also supports `rtak camera start`, `rtak camera status` and `rtak camera stop`.

Custom directories include the first eight characters of the INT8 model’s SHA-256 hash. Use the exact path shown by `rtak status`. For older cards, sort files into the model folders above or specify a single file by its original path. If the directory is missing or contains no matching files, the command reports an error and exits without searching the parent directory.
