"""Generate the 20/28 px LittleFS Chinese fonts and the built-in 20 px fallback."""

import argparse
import json
from pathlib import Path
import re
import shutil
import struct
import subprocess
import tempfile

CONVERSATIONAL_CHINESE = (
    "的一是在不了有和人这中大为上个国我以要他时来用们生到作地于出就分对成会可主发年动同工也能下过子说产种面而方后多定行学法所民得经"
    "十三之进着等部度家电力里如水化高自二理起小物现实加量都两体制机当使点从业本去把性好应开它合还因由其些然前外天政四日那社义事平"
    "形相全表间样与关各重新线内数正心反你明看原又么利比或但质气第向道命此变条只没结解问意建月公无系军很情者最立代想已通并提直题党"
    "程展五果料象员革位入常文总次品式活设及管特件长求老头基资边流路级少图山统接知较将组见计别她手角期根论运农指几九区强放决西被干"
    "做必战先回则任取据处队南给色光门即保治北造百规热领七海口东导器压志世金增争济阶油思术极交受联什认六共权收证改清己美再采转更单"
    "风切打白教速花带安场身车例真务具万每目至达走积示议声报斗完类八离华名确才科张信马节话米整空元况今集温传土许步群广石记需段研界"
    "拉林律叫且究观越织装影算低持音众书布复容儿须际商非验连断深难近矿千周委素技备半办青省列习响约支般史感劳便团往酸历市克何除消构"
    "府称太准精值号率族维划选标写存候毛亲快效斯院查江型眼王按格养易置派层片始却专状育厂京识适属圆包火住调满县局照参红细引听该铁价"
    "严首底液官德调随病苏失尔死讲配女黄推显谈罪神艺呢席含企望密批营项防举球英氧势告李台落木帮轮破亚师围清远字材排供河态封另施减树"
    "溶怎止案言士均武固叶鱼波视仅费紧爱左章早朝害续轻服试食充兵源判护司足某练差致板田降黑犯负击范继兴似余坚曲输修的故城夫够送笔船"
    "占右财吃富春职觉汉画功巴跟虽杂飞检吸助升阳互初创抗考投坏策古径换未跑留钢曾端责站简述钱副尽帝射草冲承独令限阿宣环双请超微让控"
    "州良轴找否纪益依优顶础载倒房突坐针洲穿执网淡乡伊印晚败捕莫执赛梦喜欢笑哭累困睡醒早晚安嗨哈嘿哇哦啦呀吧吗呢嘛噢哼唉咦嘘呵呀"
    "抱摸拍摇晃眨眯歪低抬转跳蹦迪歌曲面舞乐律节奏拍子琴鼓吹泡泡蒲公英星星月亮太阳晴雨雪雾雷电冷暖热凉爽舒服棒赞酷萌乖巧笨傻聪明"
    "害羞脸红委屈生气惊讶疑惑思考倾听唤醒呼吸休眠喜欢比心小心心晕眩头晕帮忙提醒闹钟倒计时分钟秒小时天星期周末休息放松加油努力工作"
    "学习专注番茄钟屏幕亮度调暗调亮护眼夜间日间音量静音外放扬声器麦克风传感器倾角姿态电量充电满电低电无线网络连接断开宿主机仓库配额"
    "霾飓雹晴阴雾霜露雪雷阵℃°，。！？、：；“”‘’（）【】《》·…—～"
)


def common_chinese():
    return "".join(
        bytes((high, low)).decode("gb2312", errors="ignore")
        for high in range(0xB0, 0xD8)
        for low in range(0xA1, 0xFF)
        if high != 0xD7 or low <= 0xF9
    )


def find_font_conv():
    cached = list(Path.home().glob(".npm/_npx/*/node_modules/lv_font_conv/lv_font_conv.js"))
    node = shutil.which("node") or "/opt/homebrew/bin/node"
    if cached and Path(node).exists():
        return [node, str(cached[0])]
    return ["npx", "--yes", "--package", "lv_font_conv@1.5.3", "lv_font_conv"]


def parse_lvgl_c_to_wfnt(c_text: str, out_path: Path):
    m_lh = re.search(r"\.line_height\s*=\s*(\d+)", c_text)
    m_bl = re.search(r"\.base_line\s*=\s*(-?\d+)", c_text)
    assert m_lh and m_bl, "Missing line_height/base_line"
    line_height = int(m_lh.group(1))
    base_line = int(m_bl.group(1))

    # 1. Extract glyph_bitmap bytes
    m_bmp = re.search(r"glyph_bitmap\[\]\s*=\s*\{(.*?)\};", c_text, re.S)
    assert m_bmp, "Missing glyph_bitmap"
    bitmap_bytes = bytes(int(h, 16) for h in re.findall(r"0x[0-9a-fA-F]+", m_bmp.group(1)))

    # 2. Extract glyph_dsc entries (index 0 is placeholder)
    m_dsc = re.search(r"glyph_dsc\[\]\s*=\s*\{(.*?)\};", c_text, re.S)
    assert m_dsc, "Missing glyph_dsc"
    dsc_entries = []
    for m in re.finditer(
        r"\.bitmap_index\s*=\s*(\d+)\s*,\s*\.adv_w\s*=\s*(\d+)\s*,\s*\.box_w\s*=\s*(\d+)\s*,\s*"
        r"\.box_h\s*=\s*(\d+)\s*,\s*\.ofs_x\s*=\s*(-?\d+)\s*,\s*\.ofs_y\s*=\s*(-?\d+)",
        m_dsc.group(1),
    ):
        dsc_entries.append(tuple(int(x) for x in m.groups()))

    # 3. Extract unicode_list_* arrays
    unicode_lists = {}
    for m in re.finditer(r"unicode_list_(\d+)\[\]\s*=\s*\{(.*?)\};", c_text, re.S):
        idx = int(m.group(1))
        unicode_lists[idx] = [int(h, 16) for h in re.findall(r"0x[0-9a-fA-F]+", m.group(2))]

    # 4. Extract cmaps
    m_cmaps = re.search(r"cmaps\[\]\s*=\s*\{(.*?)\};", c_text, re.S)
    assert m_cmaps, "Missing cmaps"
    unicode_to_gid = {}
    for m in re.finditer(r"\{(.*?)\}", m_cmaps.group(1), re.S):
        body = m.group(1)
        rs = int(re.search(r"\.range_start\s*=\s*(\d+)", body).group(1))
        rl = int(re.search(r"\.range_length\s*=\s*(\d+)", body).group(1))
        gs = int(re.search(r"\.glyph_id_start\s*=\s*(\d+)", body).group(1))
        ctype = re.search(r"\.type\s*=\s*(\w+)", body).group(1)
        ul_m = re.search(r"\.unicode_list\s*=\s*(NULL|unicode_list_(\d+))", body)
        if ctype == "LV_FONT_FMT_TXT_CMAP_FORMAT0_TINY":
            for i in range(rl):
                unicode_to_gid[rs + i] = gs + i
        elif ctype == "LV_FONT_FMT_TXT_CMAP_SPARSE_TINY":
            ul_idx = int(ul_m.group(2))
            for i, rel_cp in enumerate(unicode_lists[ul_idx]):
                unicode_to_gid[rs + rel_cp] = gs + i
        else:
            raise RuntimeError(f"Unsupported cmap type: {ctype}")

    # Build sorted WFNT records:
    # Header (16B): "WFNT" (4s), version=1 (H), line_height (H), base_line (h), bpp=2 (B), reserved=0 (B), count (I)
    # Entry  (16B): unicode (I), bitmap_off (I), bitmap_len (H), adv_w (B), box_w (B), box_h (B), ofs_x (b), ofs_y (b), pad (B)
    sorted_cps = sorted(unicode_to_gid.keys())
    header_size = 16
    index_size = len(sorted_cps) * 16
    data_offset = header_size + index_size

    index_buf = bytearray()
    data_buf = bytearray()

    for cp in sorted_cps:
        gid = unicode_to_gid[cp]
        bmp_idx, adv_w_fp, box_w, box_h, ofs_x, ofs_y = dsc_entries[gid]
        adv_w = min(255, (adv_w_fp + 8) >> 4)
        byte_len = (box_w * box_h * 2 + 7) // 8
        off = data_offset + len(data_buf)
        if byte_len > 0:
            data_buf.extend(bitmap_bytes[bmp_idx : bmp_idx + byte_len])
        index_buf.extend(
            struct.pack(
                "<IIHBBBbbB",
                cp,
                off,
                byte_len,
                adv_w,
                box_w,
                box_h,
                ofs_x,
                ofs_y,
                0,
            )
        )

    header = struct.pack("<4sHHhBBI", b"WFNT", 1, line_height, base_line, 2, 0, len(sorted_cps))
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(header + index_buf + data_buf)
    print(f"Wrote {out_path} ({len(sorted_cps)} glyphs, {out_path.stat().st_size:,} bytes)")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--fallback-only", action="store_true", help="Generate the built-in font only")
    args = parser.parse_args()
    directory = Path(__file__).resolve().parent
    main_dir = directory.parent
    firmware_dir = main_dir.parent
    font = Path("managed_components/lvgl__lvgl/scripts/built_in_font/SourceHanSansSC-Normal.otf")

    ui = ""
    for pattern in ("*.hpp", "*.cpp", "shell/*.hpp", "shell/*.cpp", "services/*.hpp", "services/*.cpp", "ui/*.hpp", "ui/*.cpp"):
        for path in sorted(main_dir.glob(pattern)):
            ui += path.read_text(encoding="utf-8")

    apps_dir = firmware_dir.parent / "apps"
    for pattern in ("*/manifest.json", "*/app/*.lua"):
        for path in sorted(apps_dir.glob(pattern)):
            ui += path.read_text(encoding="utf-8")

    ui_glyphs = {char for char in ui if not char.isascii()}
    extra_glyphs = {char for char in CONVERSATIONAL_CHINESE if not char.isascii()}
    common_glyphs = ui_glyphs.union(extra_glyphs).union(common_chinese())

    # Keep the built-in fallback small and cover the system's localized strings.
    locale_text = (main_dir / "locale.hpp").read_text(encoding="utf-8")
    fallback_glyphs = {char for char in locale_text if not char.isascii()}
    fallback_glyphs.add("盘")  # Preserve the glyph for existing Lua app labels such as 键盘.
    for manifest in sorted(apps_dir.glob("*/manifest.json")):
        package = json.loads(manifest.read_text(encoding="utf-8"))["package"]
        names = package.get("name", {})
        if isinstance(names, dict):
            fallback_glyphs.update(char for char in names.get("zh-CN", "") if not char.isascii())

    conv_cmd = find_font_conv()

    fb_cmd = [
        *conv_cmd,
        "--font", str(font), "--symbols", "".join(sorted(fallback_glyphs)),
        "--size", "20", "--bpp", "2",
        "--format", "lvgl", "--no-kerning", "--no-compress",
        "--lv-include", "lvgl.h", "--lv-font-name", "watch_zh_fallback_20",
        "--output", "main/fonts/watch_zh_fallback_20.c",
    ]
    print(f"Generating the built-in 20 px fallback ({len(fallback_glyphs)} glyphs)...")
    subprocess.run(fb_cmd, cwd=firmware_dir, check=True)
    fallback_path = directory / "watch_zh_fallback_20.c"
    fallback_path.write_text(fallback_path.read_text(encoding="utf-8").rstrip() + "\n", encoding="utf-8")
    if args.fallback_only:
        return

    out_dir = firmware_dir / "littlefs" / "system" / "fonts"
    with tempfile.TemporaryDirectory() as tmp:
        for size in (20, 28):
            tmp_c = Path(tmp) / f"watch_zh_{size}.c"
            cmd = [
                *conv_cmd,
                "--font", str(font), "--symbols", "".join(sorted(common_glyphs)),
                "--size", str(size), "--bpp", "2",
                "--format", "lvgl", "--no-kerning", "--no-compress",
                "--lv-include", "lvgl.h", "--lv-font-name", f"tmp_zh_{size}",
                "--output", str(tmp_c),
            ]
            subprocess.run(cmd, cwd=firmware_dir, check=True)
            parse_lvgl_c_to_wfnt(tmp_c.read_text(encoding="utf-8"), out_dir / f"watch_zh_{size}.wfnt")


if __name__ == "__main__":
    main()
