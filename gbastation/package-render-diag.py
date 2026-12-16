"""Package a Switch NRO built with RF_RENDER_DIAG=1 bash gbastation/build-switch.sh."""
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path


def option(key, label, *values):
    values = values or ("关闭", "开启")
    result = dict(key="azahar_rf_diag_" + key, label=label, type="enum", default="0",
                menu_list=key == "preset",
                choices=[dict(value=str(i), label=v) for i, v in enumerate(values)])
    if key == "preset":
        # Keep stored IDs stable when moving the latest probes to the top.
        choices = result["choices"]
        result["choices"] = [choices[i] for i in (0, 15, 16, 17, 14, *range(1, 14))]
        result["description"] = "从 A 启动，在同一战斗场景对比 P、Q、R。每项等画面稳定后观察 10 秒，O 为低速对照。"
    if key == "check":
        result["description"] = "请开启 Info 日志和写入日志文件，测试后退出游戏并上传日志。"
    if key not in ("preset", "check"):
        result["depends_on"] = dict(azahar_rf_diag_preset="7")
        if key in ("eye", "run", "twin", "liveness", "list"):
            result["depends_on"]["azahar_rf_diag_all"] = "0"
    if key in ("decoder", "mul", "shader", "late"):
        result["restart"] = True
    return result


def section(title, *options):
    return dict(title=title, options=options)


def diagnostic_tab():
    return dict(name="渲染诊断", hostPlatforms=["switch"], sections=[
        section("对照测试 · 切换到或离开 D、E、G 后请重启游戏",
                option("preset", "诊断预设", "A 原始 RF", "B 完整绘制", "C 保守深度",
                       "D 精确乘法", "E 同步解码", "F 禁用结果复用", "G 综合兼容", "H 手动",
                       "I 深度取整", "J 允许深度相等", "K 常规深度",
                       "L 上色微调（8 级）", "M 上色微调（128 级）",
                       "N 深度预写微调", "O CPU 顶点计算", "P GPU 精确顶点",
                       "Q GPU 顶点转译", "R 双遍深度微调"),
                option("check", "抽样重绘校验（影响性能）")),
        section("手动 H · 绘制与复用",
                option("all", "强制完整绘制（覆盖下列五项）"),
                option("eye", "保留双眼重复画面"),
                option("run", "保留重复绘制序列"),
                option("twin", "保留第二遍场景绘制"),
                option("liveness", "保留不可见画面"),
                option("list", "禁用指令列表结果复用")),
        section("手动 H · 深度与缓冲",
                option("depth", "保留深度与模板"),
                option("load", "强制加载缓冲内容"),
                option("position", "深度计算", "跟随核心", "常规深度", "片元深度"),
                option("ignore", "跳过深度比较（仅排查遮挡）")),
        section("手动 H · 更改后需重启游戏",
                option("mul", "强制精确乘法"),
                option("decoder", "同步解码 GPU 指令"),
                option("late", "禁用 GPU 提前完成通知"),
                option("shader", "同步编译着色器")),
    ])


def package():
    repo = Path(__file__).resolve().parents[1]
    packer = repo.parent / "GBAStationEX/tools/cores/native/package.py"
    build = Path(os.environ.get("BUILD_DIR", repo / "build/switch-render-diag"))
    binary = build / "src/citra_switch/woplay-azahar-rf.nro"
    data = binary.read_bytes()
    assets = struct.unpack_from("<I", data, 24)[0]
    nacp = assets + struct.unpack_from("<Q", data, assets + 24)[0]
    version = data[nacp + 0x3060:nacp + 0x3070].split(b"\0")[0].decode()
    if b"[RFDiag]" not in data or not version.endswith("-diag.4"):
        raise ValueError("Expected diagnostic NRO")
    target = repo.parent / f"release/switch/modules/candidates/azahar-rf/azahar-rf-{version}-switch.zip"
    with tempfile.TemporaryDirectory() as tmp:
        stage = Path(tmp)
        source = stage / "gbastation"
        shutil.copytree(repo / "gbastation", source)
        for path in repo.iterdir():
            if path.is_file() and path.stem.lower() in ("license", "copying", "notice", "third_party"):
                shutil.copy2(path, stage)
        if (repo / "licenses").is_dir():
            shutil.copytree(repo / "licenses", stage / "licenses")
        manifest = source / "module.json"
        settings = source / "settings.json"
        module = json.loads(manifest.read_text(encoding="utf-8-sig"))
        if version != module["version"] + "-diag.4":
            raise ValueError("Inconsistent base version")
        if module["stateRevision"].encode() not in data or b"[RFDiag] passes" not in data:
            raise ValueError("Missing state format or diagnostic depth counters")
        module["version"] = version
        schema = json.loads(settings.read_text(encoding="utf-8-sig"))
        schema["tabs"].insert(0, diagnostic_tab())
        manifest.write_text(json.dumps(module), encoding="utf8")
        settings.write_text(json.dumps(schema), encoding="utf8")
        subprocess.run([sys.executable, packer, stage, "switch", binary, target], check=True)
    print(target)


if __name__ == "__main__":
    package()
