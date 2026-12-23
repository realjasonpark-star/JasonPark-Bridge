// ============================================================================
//  JasonPark Bridge - Builder/BuilderLayout.h
//  Single source of truth for the Builder UI geometry and palette.
//  The same constants drive the Win32 GDI painting code (BridgeBuilder.cpp)
//  and the 1:1 preview renderer (tools/make_builder_preview.py).
// ============================================================================
#pragma once

namespace jpb::ui {

// ---- window ---------------------------------------------------------------
inline constexpr int kWinW = 1200;
inline constexpr int kWinH = 780;
inline constexpr int kHeaderH = 92;
inline constexpr int kOuterMargin = 32;

// ---- header ---------------------------------------------------------------
inline constexpr int kLogoX = 34;
inline constexpr int kLogoY = 23;
inline constexpr int kLogoSize = 46;
inline constexpr int kBrandX = 94;
inline constexpr int kBrandY = 18;
inline constexpr int kSubtitleX = 96;
inline constexpr int kSubtitleY = 58;
inline constexpr int kPillX = 944;
inline constexpr int kPillY = 30;
inline constexpr int kPillW = 224;
inline constexpr int kPillH = 30;

// ---- source folder row ----------------------------------------------------
inline constexpr int kSrcLabelX = 32;
inline constexpr int kSrcLabelY = 106;
inline constexpr int kSrcEditX = 32;
inline constexpr int kSrcEditY = 130;
inline constexpr int kSrcEditW = 684;
inline constexpr int kSrcEditH = 36;
inline constexpr int kSrcBrowseX = 724;
inline constexpr int kSrcBrowseY = 130;
inline constexpr int kSrcBrowseW = 112;
inline constexpr int kSrcBrowseH = 36;
inline constexpr int kRecursiveBoxX = 852;
inline constexpr int kRecursiveBoxY = 139;
inline constexpr int kRecursiveBoxS = 18;
inline constexpr int kRecursiveLabelX = 878;
inline constexpr int kRecursiveLabelY = 137;
inline constexpr int kScanBtnX = 1024;
inline constexpr int kScanBtnY = 126;
inline constexpr int kScanBtnW = 144;
inline constexpr int kScanBtnH = 44;

// ---- output folder row ----------------------------------------------------
inline constexpr int kOutLabelX = 32;
inline constexpr int kOutLabelY = 182;
inline constexpr int kOutEditX = 32;
inline constexpr int kOutEditY = 206;
inline constexpr int kOutEditW = 684;
inline constexpr int kOutEditH = 36;
inline constexpr int kOutBrowseX = 724;
inline constexpr int kOutBrowseY = 206;
inline constexpr int kOutBrowseW = 112;
inline constexpr int kOutBrowseH = 36;
inline constexpr int kOpenFolderX = 852;
inline constexpr int kOpenFolderY = 206;
inline constexpr int kOpenFolderW = 152;
inline constexpr int kOpenFolderH = 36;
inline constexpr int kSandboxBoxX = 1022;
inline constexpr int kSandboxBoxY = 215;
inline constexpr int kSandboxBoxS = 18;
inline constexpr int kSandboxLabelX = 1048;
inline constexpr int kSandboxLabelY = 213;

// ---- stats bar ------------------------------------------------------------
inline constexpr int kStatsX = 32;
inline constexpr int kStatsY = 260;
inline constexpr int kStatsW = 1136;
inline constexpr int kStatsH = 34;
inline constexpr int kStatsTextX = 48;
inline constexpr int kStatsTextY = 267;
inline constexpr int kSelAllX = 950;
inline constexpr int kSelAllY = 267;
inline constexpr int kSelNoneX = 1048;
inline constexpr int kSelNoneY = 267;
// v1.3: editor window mode checkbox (default = detached / stable mode)
inline constexpr int kEmbedBoxX = 812;
inline constexpr int kEmbedBoxY = 268;
inline constexpr int kEmbedBoxS = 18;
inline constexpr int kEmbedLabelX = 836;
inline constexpr int kEmbedLabelY = 266;

// ---- table ----------------------------------------------------------------
inline constexpr int kTableX = 32;
inline constexpr int kTableHeaderY = 302;
inline constexpr int kTableHeaderH = 32;
inline constexpr int kTableRowsY = 338;
inline constexpr int kRowH = 40;
inline constexpr int kVisibleRows = 7;
inline constexpr int kColCheckX = 47;
inline constexpr int kColCheckS = 18;
inline constexpr int kColNameX = 84;
inline constexpr int kColVendorX = 456;
inline constexpr int kColArchX = 676;
inline constexpr int kColArchW = 64;
inline constexpr int kColArchH = 22;
inline constexpr int kColTypeX = 772;
inline constexpr int kColStatusX = 884;
inline constexpr int kScrollbarX = 1152;
inline constexpr int kScrollbarW = 8;

// ---- footer actions -------------------------------------------------------
inline constexpr int kFooterInfoX = 40;
inline constexpr int kFooterInfoY = 638;
inline constexpr int kProgressX = 40;
inline constexpr int kProgressY = 662;
inline constexpr int kProgressW = 420;
inline constexpr int kProgressH = 8;
inline constexpr int kLogClearX = 736;
inline constexpr int kLogClearY = 632;
inline constexpr int kLogClearW = 104;
inline constexpr int kLogClearH = 44;
inline constexpr int kOpenOutBtnX = 852;
inline constexpr int kOpenOutBtnY = 632;
inline constexpr int kOpenOutBtnW = 136;
inline constexpr int kOpenOutBtnH = 44;
inline constexpr int kBuildBtnX = 1000;
inline constexpr int kBuildBtnY = 630;
inline constexpr int kBuildBtnW = 168;
inline constexpr int kBuildBtnH = 46;

// ---- log panel ------------------------------------------------------------
inline constexpr int kLogX = 32;
inline constexpr int kLogY = 688;
inline constexpr int kLogW = 1136;
inline constexpr int kLogH = 60;
inline constexpr int kLogLine1X = 46;
inline constexpr int kLogLine1Y = 696;
inline constexpr int kLogLine2X = 46;
inline constexpr int kLogLine2Y = 718;

// ---- status bar -----------------------------------------------------------
inline constexpr int kStatusBarY = 758;
inline constexpr int kStatusLeftX = 32;
inline constexpr int kStatusLeftY = 762;
inline constexpr int kStatusRightX = 1030;
inline constexpr int kStatusRightY = 762;

// ---- palette (0xAARRGGBB ignored; 0xRRGGBB) -------------------------------
inline constexpr unsigned kColBgTop = 0x1C1710;
inline constexpr unsigned kColBgBottom = 0x110E0A;
inline constexpr unsigned kColHeaderTop = 0x231C13;
inline constexpr unsigned kColHeaderBottom = 0x17120C;
inline constexpr unsigned kColPanel = 0x1F1A13;
inline constexpr unsigned kColPanelAlt = 0x19140E;
inline constexpr unsigned kColPanelRaised = 0x2A2219;
inline constexpr unsigned kColBorder = 0x4C3C24;
inline constexpr unsigned kColBorderSoft = 0x342919;
inline constexpr unsigned kColGold = 0xE3C67E;
inline constexpr unsigned kColGoldBright = 0xF7E5B8;
inline constexpr unsigned kColGoldMid = 0xBE9A52;
inline constexpr unsigned kColBronze = 0x8A6B35;
inline constexpr unsigned kColText = 0xF2E7D0;
inline constexpr unsigned kColTextMuted = 0xB9A884;
inline constexpr unsigned kColTextDim = 0x7E7057;
inline constexpr unsigned kColSuccess = 0x9FD58B;
inline constexpr unsigned kColWarn = 0xE8B85E;
inline constexpr unsigned kColError = 0xE27F6E;
inline constexpr unsigned kColRowHover = 0x2A2117;
inline constexpr unsigned kColRowSelected = 0x2D2418;
inline constexpr unsigned kColRowOdd = 0x1C1711;
inline constexpr unsigned kColBtnTextDark = 0x1A130A;
inline constexpr unsigned kColArch32Bg = 0x3B2D19;
inline constexpr unsigned kColArch32Text = 0xEBCB86;
inline constexpr unsigned kColArch64Bg = 0x473A21;
inline constexpr unsigned kColArch64Text = 0xF7E5B8;
inline constexpr unsigned kColProgressTrack = 0x2A2117;
inline constexpr unsigned kColSuccessBg = 0x22301C;

// ---- custom window messages used by the scanner thread ---------------------
inline constexpr unsigned kMsgScanProgress = 0x8001;  // WM_APP + 1
inline constexpr unsigned kMsgScanDone = 0x8002;      // WM_APP + 2

}  // namespace jpb::ui
