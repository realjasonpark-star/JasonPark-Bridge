#!/usr/bin/env python3
"""JasonPark Bridge Builder - 1:1 UI preview renderer.

Reads the geometry and palette constants directly from Source/Builder/BuilderLayout.h
(so the preview is guaranteed to match the Win32 GDI layout) and renders the
1200x780 builder window with a sample scan list.
"""
import os
import re
import sys
from PIL import Image, ImageDraw, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LAYOUT_H = os.path.join(ROOT, "Source", "Builder", "BuilderLayout.h")

FONT_SERIF_BOLD = "/usr/share/fonts/truetype/liberation/LiberationSerif-Bold.ttf"
FONT_SERIF_IT = "/usr/share/fonts/truetype/liberation/LiberationSerif-Italic.ttf"
FONT_KR = "/usr/share/fonts/pickle-hwp/NotoSansCJKkr-Regular.ttf"
FONT_MONO = "/usr/share/fonts/pickle-hwp/NotoSansMonoCJKkr-Regular.ttf"
FONT_LATIN = "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf"
FONT_LATIN_BOLD = "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf"


def parse_layout(path):
    text = open(path, encoding="utf-8").read()
    values = {}
    for m in re.finditer(r"inline\s+constexpr\s+(?:int|unsigned)\s+(\w+)\s*=\s*([^;]+);", text):
        name, expr = m.group(1), m.group(2).strip()
        if expr.lower().startswith("0x"):
            values[name] = int(expr, 16)
        else:
            try:
                values[name] = int(expr, 10)
            except ValueError:
                pass
    return values


L = parse_layout(LAYOUT_H)
S = 2  # supersampling factor
W, H = L["kWinW"], L["kWinH"]


def rgb(v):
    return ((v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF)


def rgba(v, a=255):
    r, g, b = rgb(v)
    return (r, g, b, a)


def mix(c1, c2, t):
    a, b = rgb(c1), rgb(c2)
    return tuple(int(round(a[i] * (1 - t) + b[i] * t)) for i in range(3))


def font(path, size, weight_bold=False):
    f = ImageFont.truetype(path, int(round(size * S)))
    return f


def kr_font(size):
    return font(FONT_KR, size)


def draw_text(d, x, y, w, h, text, fnt, color, align="left", bold=False, ellipsis=True):
    """Draws single-line text vertically centred in (x,y,w,h) (1x coordinates)."""
    X, Y, Wp, Hp = x * S, y * S, w * S, h * S
    bbox = d.textbbox((0, 0), text, font=fnt, stroke_width=(1 if bold else 0))
    tw = bbox[2] - bbox[0]
    if ellipsis and tw > Wp:
        t = text
        while len(t) > 1 and d.textbbox((0, 0), t + "…", font=fnt, stroke_width=(1 if bold else 0))[2] > Wp:
            t = t[:-1]
        text = t + "…"
        bbox = d.textbbox((0, 0), text, font=fnt, stroke_width=(1 if bold else 0))
        tw = bbox[2] - bbox[0]
    if align == "center":
        tx = X + (Wp - tw) / 2 - bbox[0]
    elif align == "right":
        tx = X + Wp - tw - bbox[0]
    else:
        tx = X - bbox[0]
    ty = Y + (Hp - (bbox[3] - bbox[1])) / 2 - bbox[1]
    d.text((tx, ty), text, font=fnt, fill=color + (255,) if len(color) == 3 else color, stroke_width=(1 if bold else 0))


def rrect(d, x, y, w, h, r, fill, outline=None, width=1):
    d.rounded_rectangle(
        [x * S, y * S, (x + w) * S, (y + h) * S],
        radius=r * S,
        fill=fill,
        outline=outline,
        width=int(round(width * S)) if outline else 0,
    )


def vertical_gradient(w, h, top, bottom):
    img = Image.new("RGB", (w, h))
    px = img.load()
    for yy in range(h):
        t = yy / max(1, h - 1)
        c = mix(top, bottom, t)
        for xx in range(0):  # pragma: no cover - keep fast with draw below
            pass
        ImageDraw.Draw(img).line([(0, yy), (w, yy)], fill=c)
    return img


def rrect_gradient(base, x, y, w, h, r, top, bottom, outline=None, width=1):
    X, Y, Wp, Hp = x * S, y * S, w * S, h * S
    grad = vertical_gradient(Wp, Hp, top, bottom)
    mask = Image.new("L", (Wp, Hp), 0)
    ImageDraw.Draw(mask).rounded_rectangle([0, 0, Wp - 1, Hp - 1], radius=r * S, fill=255)
    base.paste(grad, (X, Y), mask)
    if outline is not None:
        ImageDraw.Draw(base).rounded_rectangle([X, Y, X + Wp - 1, Y + Hp - 1], radius=r * S, outline=outline, width=int(round(width * S)))


def solid(base, x, y, w, h, color):
    ImageDraw.Draw(base).rectangle([x * S, y * S, (x + w) * S - 1, (y + h) * S - 1], fill=color)


def paint_checkbox(d, x, y, size, checked, hovered=False):
    border = rgb(L["kColGoldBright"]) if hovered else rgb(L["kColBronze"])
    fill = rgb(L["kColGoldMid"]) if checked else rgb(L["kColPanelAlt"])
    rrect(d, x, y, size, size, 5, fill, border, 1.2)
    if checked:
        pts = [
            ((x + size * 0.24) * S, (y + size * 0.52) * S),
            ((x + size * 0.43) * S, (y + size * 0.71) * S),
            ((x + size * 0.77) * S, (y + size * 0.31) * S),
        ]
        d.line(pts, fill=rgb(L["kColBtnTextDark"]), width=int(round(2.2 * S)), joint="curve")


def paint_button(base, d, x, y, w, h, label, style="normal", hovered=False, pressed=False):
    r = 8
    if style == "gold":
        top = 0xFBEAC2 if hovered else L["kColGoldBright"]
        bot = 0xA98544 if pressed else L["kColGoldMid"]
        rrect_gradient(base, x, y, w, h, r, top, bot, outline=(255, 242, 208), width=1.2)
        # subtle inner top highlight
        d.line([(x + 10) * S, (y + 2) * S, (x + w - 10) * S, (y + 2) * S], fill=(255, 250, 232, 150), width=S)
        draw_text(d, x, y - 1, w, h, label, font(FONT_KR, 15), rgb(L["kColBtnTextDark"]), "center", bold=True)
    elif style == "disabled":
        rrect(d, x, y, w, h, r, rgb(L["kColPanel"]), rgb(L["kColBorderSoft"]), 1)
        draw_text(d, x, y, w, h, label, font(FONT_KR, 15), rgb(L["kColTextDim"]), "center")
    else:
        fill = 0x231B12 if pressed else (0x352A1D if hovered else L["kColPanelRaised"])
        border = L["kColGold"] if hovered else L["kColBronze"]
        rrect(d, x, y, w, h, r, rgb(fill), rgb(border), 1.2)
        # faint bevel line
        d.line([(x + 10) * S, (y + 2) * S, (x + w - 10) * S, (y + 2) * S], fill=(255, 235, 190, 22), width=S)
        draw_text(d, x, y, w, h, label, font(FONT_KR, 15), rgb(L["kColGold"] if not hovered else L["kColGoldBright"]), "center")


def main(out_path):
    base = Image.new("RGB", (W * S, H * S), rgb(L["kColBgBottom"]))
    # full window background gradient
    bg = vertical_gradient(W * S, H * S, L["kColBgTop"], L["kColBgBottom"])
    base.paste(bg, (0, 0))

    # subtle brushed texture (horizontal hairlines, low contrast)
    tex = Image.new("RGBA", (W * S, H * S), (0, 0, 0, 0))
    td = ImageDraw.Draw(tex)
    for yy in range(0, H * S, 4):
        td.line([(0, yy), (W * S, yy)], fill=(255, 225, 170, 5), width=1)
    base = Image.alpha_composite(base.convert("RGBA"), tex).convert("RGB")

    # ---------------- header ----------------
    hdr = vertical_gradient(W * S, L["kHeaderH"] * S, L["kColHeaderTop"], L["kColHeaderBottom"])
    base.paste(hdr, (0, 0))
    solid(base, 0, L["kHeaderH"] - 2, W, 1, rgb(L["kColBorderSoft"]))
    solid(base, 0, L["kHeaderH"] - 1, W, 1, rgb(L["kColBorder"]))

    d = ImageDraw.Draw(base, "RGBA")

    # logo diamond emblem
    cx = L["kLogoX"] + L["kLogoSize"] / 2
    cy = L["kLogoY"] + L["kLogoSize"] / 2
    dd = L["kLogoSize"] / 2
    outer = [(cx * S, (cy - dd) * S), ((cx + dd) * S, cy * S), (cx * S, (cy + dd) * S), ((cx - dd) * S, cy * S)]
    inner = [
        (cx * S, (cy - dd + 5) * S),
        ((cx + dd - 5) * S, cy * S),
        (cx * S, (cy + dd - 5) * S),
        ((cx - dd + 5) * S, cy * S),
    ]
    d.polygon(outer, fill=(0x30, 0x25, 0x1A, 255), outline=rgba(L["kColGold"]), width=int(2 * S))
    d.polygon(inner, fill=rgba(L["kColBronze"]), outline=rgba(L["kColGoldMid"]), width=S)
    draw_text(d, cx - 24, cy - 11, 48, 22, "JP", font(FONT_SERIF_BOLD, 15), rgb(L["kColGoldBright"]), "center")

    # brand + subtitle
    brand_font = font(FONT_SERIF_BOLD, 30)
    draw_text(d, L["kBrandX"], L["kBrandY"], 640, 40, "JasonPark Bridge", brand_font, rgb(L["kColText"]))
    # soft gold accent dot after the brand
    sub_font = font(FONT_SERIF_BOLD, 12.5)
    draw_text(d, L["kSubtitleX"], L["kSubtitleY"], 640, 18, "VST2  →  VST3   BRIDGE BUILDER", sub_font,
              rgb(L["kColGoldMid"]))

    # header pill
    rrect(d, L["kPillX"], L["kPillY"], L["kPillW"], L["kPillH"], L["kPillH"] // 2,
          rgba(L["kColPanelRaised"]), rgba(L["kColBronze"]), 1.2)
    draw_text(d, L["kPillX"], L["kPillY"], L["kPillW"], L["kPillH"], "32 / 64-BIT   ·   VST 3.8.0",
              kr_font(13), rgb(L["kColGold"]), "center", bold=True)

    # ---------------- rows: source / output ----------------
    f_label = kr_font(13)
    f_body = kr_font(15)
    f_body_bold = kr_font(15)
    f_small = kr_font(13)
    f_small_bold = kr_font(13)
    f_mono = font(FONT_MONO, 13)

    draw_text(d, L["kSrcLabelX"], L["kSrcLabelY"], 400, 16, "소스 VST2 폴더  (.dll)", f_label, rgb(L["kColTextMuted"]), bold=True)
    rrect(d, L["kSrcEditX"], L["kSrcEditY"], L["kSrcEditW"], L["kSrcEditH"], 6, rgb(L["kColPanelAlt"]), rgb(L["kColBorderSoft"]), 1)
    draw_text(d, L["kSrcEditX"] + 12, L["kSrcEditY"], L["kSrcEditW"] - 24, L["kSrcEditH"],
              r"C:\Users\박재선\Documents\VST Plugins (x86)", f_body, rgb(L["kColText"]))
    paint_button(base, d, L["kSrcBrowseX"], L["kSrcBrowseY"], L["kSrcBrowseW"], L["kSrcBrowseH"], "찾아보기…")
    paint_checkbox(d, L["kRecursiveBoxX"], L["kRecursiveBoxY"], L["kRecursiveBoxS"], True)
    draw_text(d, L["kRecursiveLabelX"], L["kRecursiveLabelY"], 140, 22, "하위 폴더 포함", f_body, rgb(L["kColText"]))
    paint_button(base, d, L["kScanBtnX"], L["kScanBtnY"], L["kScanBtnW"], L["kScanBtnH"], "스캔", "gold")

    draw_text(d, L["kOutLabelX"], L["kOutLabelY"], 400, 16, "출력 VST3 폴더", f_label, rgb(L["kColTextMuted"]), bold=True)
    rrect(d, L["kOutEditX"], L["kOutEditY"], L["kOutEditW"], L["kOutEditH"], 6, rgb(L["kColPanelAlt"]), rgb(L["kColBorderSoft"]), 1)
    draw_text(d, L["kOutEditX"] + 12, L["kOutEditY"], L["kOutEditW"] - 24, L["kOutEditH"],
              r"C:\Program Files\Common Files\VST3\JasonPark Bridged", f_body, rgb(L["kColText"]))
    paint_button(base, d, L["kOutBrowseX"], L["kOutBrowseY"], L["kOutBrowseW"], L["kOutBrowseH"], "찾아보기…")
    paint_button(base, d, L["kOpenFolderX"], L["kOpenFolderY"], L["kOpenFolderW"], L["kOpenFolderH"], "출력 폴더 열기")
    paint_checkbox(d, L["kSandboxBoxX"], L["kSandboxBoxY"], L["kSandboxBoxS"], False)
    draw_text(d, L["kSandboxLabelX"], L["kSandboxLabelY"], 130, 22, "64비트 샌드박스", f_small, rgb(L["kColText"]))

    # ---------------- stats bar ----------------
    rrect(d, L["kStatsX"], L["kStatsY"], L["kStatsW"], L["kStatsH"], 6, rgb(L["kColPanel"]), rgb(L["kColBorderSoft"]), 1)
    stats_text = "감지된 VST2 플러그인 7   ·   선택 5   ·   32-bit 4 / 64-bit 3   ·   스캔 완료"
    draw_text(d, L["kStatsTextX"], L["kStatsTextY"], 800, 22, stats_text, f_body, rgb(L["kColText"]))
    draw_text(d, L["kSelAllX"], L["kSelAllY"], 84, 22, "모두 선택", f_small_bold, rgb(L["kColGold"]), bold=True)
    draw_text(d, L["kSelNoneX"], L["kSelNoneY"], 84, 22, "모두 해제", f_small_bold, rgb(L["kColGold"]), bold=True)

    # ---------------- table header ----------------
    rrect(d, L["kTableX"], L["kTableHeaderY"], L["kStatsW"], L["kTableHeaderH"], 6, rgb(L["kColPanelAlt"]), rgb(L["kColBorderSoft"]), 1)
    paint_checkbox(d, L["kColCheckX"], L["kTableHeaderY"] + 7, L["kColCheckS"], False)
    hy = L["kTableHeaderY"]
    hh = L["kTableHeaderH"]
    draw_text(d, L["kColNameX"], hy, 300, hh, "플러그인 이름", f_small_bold, rgb(L["kColTextMuted"]), bold=True)
    draw_text(d, L["kColVendorX"], hy, 180, hh, "벤더", f_small_bold, rgb(L["kColTextMuted"]), bold=True)
    draw_text(d, L["kColArchX"], hy, 90, hh, "아키텍처", f_small_bold, rgb(L["kColTextMuted"]), bold=True)
    draw_text(d, L["kColTypeX"], hy, 100, hh, "종류", f_small_bold, rgb(L["kColTextMuted"]), bold=True)
    draw_text(d, L["kColStatusX"], hy, 240, hh, "상태", f_small_bold, rgb(L["kColTextMuted"]), bold=True)

    # ---------------- sample rows ----------------
    rows = [
        dict(name="TAL-Chorus-LX", vendor="TAL Software", arch="x86", type="Fx", checked=True, status="생성됨", st=rgb(L["kColSuccess"])),
        dict(name="Vintage EQ-73", vendor="Antique Audio Labs", arch="x86", type="Fx", checked=True, status="생성됨", st=rgb(L["kColSuccess"])),
        dict(name="Dexed", vendor="Digital Suburban", arch="x64", type="Instrument", checked=True, status="생성됨", st=rgb(L["kColSuccess"])),
        dict(name="OB-Xd", vendor="discoDSP", arch="x64", type="Instrument", checked=True, status="생성됨", st=rgb(L["kColSuccess"])),
        dict(name="Tape Delay-2", vendor="Plugins That Rock", arch="x86", type="Fx", checked=True, status="생성됨", st=rgb(L["kColSuccess"])),
        dict(name="Loudness Limiter", vendor="Mastering Works", arch="x64", type="Fx", checked=False, status="준비됨", st=rgb(L["kColTextMuted"])),
        dict(name="Broken Legacy Synth", vendor="Unknown Vendor", arch="x86", type="Instrument", checked=False, status="오류 · 타임아웃", st=rgb(L["kColError"])),
    ]
    selected_row = 4
    for vi, r in enumerate(rows):
        y = L["kTableRowsY"] + vi * L["kRowH"]
        if vi == selected_row:
            solid(base, L["kTableX"], y, L["kStatsW"], L["kRowH"], rgb(L["kColRowSelected"]))
            solid(base, L["kTableX"], y, 3, L["kRowH"], rgb(L["kColGold"]))
        elif vi & 1:
            solid(base, L["kTableX"], y, L["kStatsW"], L["kRowH"], rgb(L["kColRowOdd"]))
        solid(base, L["kTableX"], y + L["kRowH"] - 1, L["kStatsW"], 1, rgb(L["kColBorderSoft"]))

        paint_checkbox(d, L["kColCheckX"], y + (L["kRowH"] - L["kColCheckS"]) // 2, L["kColCheckS"], r["checked"])
        draw_text(d, L["kColNameX"], y, 360, L["kRowH"], r["name"], f_body_bold, rgb(L["kColText"]), bold=True)
        draw_text(d, L["kColVendorX"], y, 210, L["kRowH"], r["vendor"], f_body, rgb(L["kColTextMuted"]))
        x64 = r["arch"] == "x64"
        pill_y = y + (L["kRowH"] - L["kColArchH"]) // 2
        rrect(d, L["kColArchX"], pill_y, L["kColArchW"], L["kColArchH"], L["kColArchH"] // 2,
              rgb(L["kColArch64Bg"] if x64 else L["kColArch32Bg"]),
              rgb(L["kColGold"] if x64 else L["kColBronze"]), 1)
        draw_text(d, L["kColArchX"], pill_y, L["kColArchW"], L["kColArchH"], "64-bit" if x64 else "32-bit",
                  f_small_bold, rgb(L["kColArch64Text"] if x64 else L["kColArch32Text"]), "center", bold=True)
        draw_text(d, L["kColTypeX"], y, 110, L["kRowH"], r["type"], f_body,
                  rgb(L["kColGold"] if r["type"] == "Instrument" else L["kColTextMuted"]))
        draw_text(d, L["kColStatusX"], y, 270, L["kRowH"], r["status"], f_body, r["st"])

    # ---------------- footer actions ----------------
    footer = "완료: 5개 생성 · 실패 0 · 선택 5 / 전체 7"
    draw_text(d, L["kFooterInfoX"], L["kFooterInfoY"], 660, 20, footer, f_body, rgb(L["kColGoldBright"]))
    rrect(d, L["kProgressX"], L["kProgressY"], L["kProgressW"], L["kProgressH"], 4, rgb(L["kColProgressTrack"]), rgb(L["kColBorderSoft"]), 1)
    rrect_gradient(base, L["kProgressX"], L["kProgressY"], L["kProgressW"], L["kProgressH"], 4,
                   L["kColGoldBright"], L["kColGoldMid"], outline=rgba(L["kColGold"]), width=1)
    paint_button(base, d, L["kLogClearX"], L["kLogClearY"], L["kLogClearW"], L["kLogClearH"], "로그 지우기")
    paint_button(base, d, L["kOpenOutBtnX"], L["kOpenOutBtnY"], L["kOpenOutBtnW"], L["kOpenOutBtnH"], "출력 폴더 열기")
    paint_button(base, d, L["kBuildBtnX"], L["kBuildBtnY"], L["kBuildBtnW"], L["kBuildBtnH"], "BRIDGE 생성", "gold")

    # ---------------- log panel ----------------
    rrect(d, L["kLogX"], L["kLogY"], L["kLogW"], L["kLogH"], 6, rgb(L["kColPanelAlt"]), rgb(L["kColBorderSoft"]), 1)
    log1 = "14:02:12  [OK] Tape Delay-2.vst3  ←  Tape Delay-2.dll  (x86)"
    log2 = "14:02:12  [OK] OB-Xd.vst3  ←  OB-Xd.dll  (x64)  ·  moduleinfo.json + bridge.ini"
    draw_text(d, L["kLogLine1X"], L["kLogLine1Y"], L["kLogW"] - 28, 20, log1, f_mono, rgb(L["kColTextMuted"]))
    draw_text(d, L["kLogLine2X"], L["kLogLine2Y"], L["kLogW"] - 28, 20, log2, f_mono, rgb(L["kColTextDim"]))

    # ---------------- status bar ----------------
    solid(base, 0, L["kStatusBarY"] - 1, W, 1, rgb(L["kColBorderSoft"]))
    draw_text(d, L["kStatusLeftX"], L["kStatusLeftY"], 820, 16,
              "JasonPark Audio  ·  VST 3.8.0 (MIT SDK)  ·  JasonParkBridgeHelper32.exe 동봉",
              f_small, rgb(L["kColTextDim"]))
    draw_text(d, L["kStatusRightX"], L["kStatusRightY"], 140, 16, "Builder 1.0.0", f_small, rgb(L["kColTextDim"]), "right")

    # final downscale to 1:1
    final = base.resize((W, H), Image.LANCZOS)
    final.save(out_path, "PNG", optimize=True)
    print("wrote", out_path, final.size)


if __name__ == "__main__":
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "..", "..", "downloads",
                                                             "jasonpark_bridge_builder_ui_preview.png")
    main(os.path.abspath(out))
