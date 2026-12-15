"""Build the M55 BSP with the Python 3 Env shipped by RT-Thread Studio."""
import os
from pathlib import Path
import shutil
import subprocess
import sys


def build():
    root = Path(__file__).resolve().parents[1]
    debug = root / "Debug"
    elf, image = debug / "rtthread.elf", debug / "rtthread.hex"
    clean = sys.argv[1:] == ["-c"]
    if not clean and sys.argv[1:] not in ([], ["all"]):
        raise SystemExit("error: expected all or -c")

    # 清理或构建失败时，不让下载按钮继续使用旧镜像。
    for output in (image, elf):
        output.unlink(missing_ok=True)
    ide = Path(sys.executable).parents[5]
    gcc = ide / "repo/Extract/ToolChain_Support_Packages/ARM/GNU_Tools_for_ARM_Embedded_Processors/13.3/bin"
    if not (gcc / "arm-none-eabi-gcc.exe").is_file():
        raise SystemExit("error: Install Arm GNU 13.3 in RT-Thread Studio SDK Manager")
    env = dict(os.environ, RTT_EXEC_PATH=str(gcc), PATH=str(gcc) + os.pathsep + os.environ["PATH"])
    env.pop("RTT_ROOT", None)
    env.pop("RTT_CC", None)
    args = [sys.executable, "-E", "-B", "-X", "utf8", "-m", "SCons", "-c" if clean else "-j6"]
    if subprocess.run(args, cwd=root, env=env).returncode:
        raise SystemExit("error: SCons build failed")
    if clean:
        return

    debug.mkdir(exist_ok=True)
    shutil.copyfile(root / "rt-thread.elf", elf)
    shutil.copyfile(root / "rtthread.hex", image)
    print(f"Edgi-Talk M55: {image}")


if __name__ == "__main__":
    build()
