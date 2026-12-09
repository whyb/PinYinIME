#include "settings_window.h"

#include <windowsx.h>
#include <commctrl.h>
#include <commdlg.h>
#include <gdiplus.h>
#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <functional>
#include <memory>
#include <numeric>
#include <sstream>
#include <utility>
#include <vector>

#include "../shared/candidate_renderer.h"
#include "../shared/dpi_helper.h"
#include "../shared/ime_ipc.h"
#include "../shared/utf_utils.h"
#include "../shared/runtime_paths.h"
#include "pinyin_version.h"
#include "resource.h"
#include "registration.h"

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "shell32.lib")

extern PinyinSettings g_settings;

namespace {

using namespace Gdiplus;

constexpr wchar_t kSettingsClass[] = L"PinyinIMESettingsRedesign";
constexpr wchar_t kSettingsTitle[] = L"极简拼音输入法";

enum UiId : int {
    NavGeneral = 100,
    NavAppearance,
    NavFuzzy,
    NavAdvanced,
    NavAbout,

    InputModeControl = 200,
    DoubleSchemeControl,
    CandidateCountControl,
    ToggleHotkeyControl,
    ConversionControl,
    MixedChineseEnglishControl,
    VerticalLayoutControl,
    ChinesePunctuationControl,

    SkinControl = 300,
    CustomColorControl,
    FontNameControl,
    FontSizeControl,
    ShowGearControl,
    RoundedCornerControl,
    ManageDictionaryControl,

    FuzzyZControl = 400,
    FuzzyCControl,
    FuzzySControl,
    FuzzyNControl,
    FuzzyFControl,
    FuzzyRControl,
    FuzzyAnAngControl,
    FuzzyEnControl,
    FuzzyInControl,
    FuzzyHuangWangControl,
    FuzzySelectAllControl,
    FuzzyClearAllControl,

    PageUpDownControl = 500,
    PageMinusEqualsControl,
    PageCommaPeriodControl,
    PageTabControl,
    PageBracketControl,

    OpenKeyboardSettingsControl = 600,
    UninstallApplicationControl,

    AboutAuthorControl = 700,
    AboutProjectControl,

    HighSpeedEnabledControl = 800,
    HighSpeedLengthControl,
    HighSpeedWindowControl,
    HighSpeedInputDecisionControl,
    HighSpeedBackspaceDecisionControl,
    HighSpeedFrequencyControl,
    HighSpeedBackspaceFrequencyControl,
    HighSpeedInputResumeControl,
    HighSpeedBackspaceResumeControl,

    RestoreDefaultsControl
};

enum class UiKind {
    Nav,
    Segment,
    Combo,
    Switch,
    Button,
    PrimaryButton,
    DangerButton,
    ColorButton,
    Link
};

struct UiControl {
    UiId id = RestoreDefaultsControl;
    UiKind kind = UiKind::Button;
    RECT rect{};
    int panel = -1;
    bool disabled = false;
};

struct ThemePalette {
    COLORREF window = RGB(244, 247, 243);
    COLORREF title = RGB(251, 252, 250);
    COLORREF sidebar = RGB(247, 250, 246);
    COLORREF card = RGB(255, 255, 255);
    COLORREF group = RGB(249, 251, 248);
    COLORREF border = RGB(224, 232, 223);
    COLORREF borderStrong = RGB(207, 220, 206);
    COLORREF text = RGB(35, 52, 39);
    COLORREF muted = RGB(104, 120, 106);
    COLORREF accent = RGB(45, 105, 67);
    COLORREF accentHover = RGB(36, 91, 57);
    COLORREF accentSoft = RGB(228, 241, 231);
    COLORREF danger = RGB(177, 57, 57);
    COLORREF dangerSoft = RGB(253, 237, 237);
    COLORREF success = RGB(47, 132, 78);
};

int S(int px, UINT dpi) {
    return std::max(1, MulDiv(px, static_cast<int>(dpi), 96));
}

RECT MakeRect(int left, int top, int right, int bottom, UINT dpi) {
    return RECT{S(left, dpi), S(top, dpi), S(right, dpi), S(bottom, dpi)};
}

bool PointInRect(const RECT& rect, POINT pt) {
    return pt.x >= rect.left && pt.x < rect.right && pt.y >= rect.top && pt.y < rect.bottom;
}

Color ToColor(COLORREF color, BYTE alpha = 255) {
    return Color(alpha, GetRValue(color), GetGValue(color), GetBValue(color));
}

COLORREF MixColor(COLORREF a, COLORREF b, int percentB) {
    percentB = std::clamp(percentB, 0, 100);
    const int percentA = 100 - percentB;
    return RGB((GetRValue(a) * percentA + GetRValue(b) * percentB) / 100,
               (GetGValue(a) * percentA + GetGValue(b) * percentB) / 100,
               (GetBValue(a) * percentA + GetBValue(b) * percentB) / 100);
}

int Luminance(COLORREF color) {
    return (GetRValue(color) * 299 + GetGValue(color) * 587 + GetBValue(color) * 114) / 1000;
}

void AddRoundRect(GraphicsPath& path, const RECT& rect, int radius) {
    const int width = rect.right - rect.left;
    const int height = rect.bottom - rect.top;
    if (width <= 0 || height <= 0) return;
    path.Reset();
    path.StartFigure();
    if (radius <= 0) {
        path.AddRectangle(Rect(rect.left, rect.top, width, height));
        path.CloseFigure();
        return;
    }
    const int diameter = std::max(2, std::min({radius * 2, width, height}));
    path.AddArc(rect.left, rect.top, diameter, diameter, 180.0f, 90.0f);
    path.AddArc(rect.right - diameter, rect.top, diameter, diameter, 270.0f, 90.0f);
    path.AddArc(rect.right - diameter, rect.bottom - diameter, diameter, diameter, 0.0f, 90.0f);
    path.AddArc(rect.left, rect.bottom - diameter, diameter, diameter, 90.0f, 90.0f);
    path.CloseFigure();
}

void FillRoundRect(Graphics& graphics, const RECT& rect, int radius, COLORREF color,
                   BYTE alpha = 255) {
    GraphicsPath path;
    AddRoundRect(path, rect, radius);
    SolidBrush brush(ToColor(color, alpha));
    graphics.FillPath(&brush, &path);
}

void StrokeRoundRect(Graphics& graphics, const RECT& rect, int radius, COLORREF color,
                     int width, BYTE alpha = 255) {
    GraphicsPath path;
    AddRoundRect(path, rect, radius);
    Pen pen(ToColor(color, alpha), static_cast<REAL>(std::max(1, width)));
    graphics.DrawPath(&pen, &path);
}

void FillCircle(Graphics& graphics, const RECT& rect, COLORREF color, BYTE alpha = 255) {
    SolidBrush brush(ToColor(color, alpha));
    graphics.FillEllipse(&brush, rect.left, rect.top,
                         rect.right - rect.left, rect.bottom - rect.top);
}

HFONT CreateUiFont(int logicalPx, int weight, UINT dpi, const wchar_t* face = L"Microsoft YaHei UI") {
    return CreateFontW(-S(logicalPx, dpi), 0, 0, 0, weight, FALSE, FALSE, FALSE,
                       DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                       CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, face);
}

void DrawTextLine(HDC hdc,
                  const std::wstring& text,
                  RECT rect,
                  HFONT font,
                  COLORREF color,
                  UINT format = DT_LEFT | DT_VCENTER | DT_SINGLELINE) {
    HGDIOBJ oldFont = SelectObject(hdc, font);
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, color);
    DrawTextW(hdc, text.c_str(), static_cast<int>(text.size()), &rect, format);
    SelectObject(hdc, oldFont);
}

std::wstring VkHotkeyText(DWORD hotkey, DWORD modifier) {
    std::wstring result;
    if (modifier == VK_CONTROL) result = L"Ctrl + ";
    else if (modifier == VK_MENU) result = L"Alt + ";
    if (hotkey == VK_SHIFT) result += L"Shift";
    else if (hotkey == VK_SPACE) result += L"Space";
    else result += L"Shift";
    return result;
}

int HotkeyIndex(DWORD hotkey, DWORD modifier) {
    if (hotkey != VK_SHIFT) return 0;
    if (modifier == VK_CONTROL) return 1;
    if (modifier == VK_MENU) return 2;
    return 0;
}

void ApplyHotkeyIndex(int index, DWORD& hotkey, DWORD& modifier) {
    hotkey = VK_SHIFT;
    modifier = index == 1 ? VK_CONTROL : (index == 2 ? VK_MENU : 0);
}

std::vector<std::wstring> EnumSystemFonts() {
    std::vector<std::wstring> fonts;
    HDC hdc = GetDC(nullptr);
    if (!hdc) return fonts;
    LOGFONTW filter{};
    filter.lfCharSet = DEFAULT_CHARSET;
    EnumFontFamiliesExW(hdc, &filter,
        [](const LOGFONTW* lf, const TEXTMETRICW*, DWORD type, LPARAM param) -> int {
            auto* values = reinterpret_cast<std::vector<std::wstring>*>(param);
            if ((type & TRUETYPE_FONTTYPE) && lf->lfFaceName[0] != L'@') {
                std::wstring name = lf->lfFaceName;
                if (std::find(values->begin(), values->end(), name) == values->end()) {
                    values->push_back(std::move(name));
                }
            }
            return 1;
        }, reinterpret_cast<LPARAM>(&fonts), 0);
    ReleaseDC(nullptr, hdc);
    std::sort(fonts.begin(), fonts.end());
    return fonts;
}

bool DefaultPersistSettings(const ImeSettings& settings) {
    pinyin_paths::EnsurePinyinDataDirectoriesW();
    const std::string path = pinyin_paths::Utf8FromWide(pinyin_paths::GetPinyinSettingsPathW());
    if (!settings.saveToFile(path)) return false;
    g_settings = settings;
    return true;
}

void DefaultNotifySettingsChanged(const ImeSettings&) {
    const UINT message = RegisterWindowMessageW(PinyinIME_MSG_SETTINGS_CHANGED);
    if (message) PostMessageW(HWND_BROADCAST, message, 0, 0);
}

void DefaultOpenUserDictionary(HWND owner) {
    pinyin_paths::EnsurePinyinDataDirectoriesW();
    const std::wstring path = pinyin_paths::GetPinyinUserDictPathW();
    HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    const std::wstring parameters = L"\"" + path + L"\"";
    if (reinterpret_cast<INT_PTR>(ShellExecuteW(owner, L"open", L"notepad.exe",
                                               parameters.c_str(), nullptr, SW_SHOWNORMAL)) <= 32) {
        MessageBoxW(owner, L"无法打开 user.dict。请检查应用目录权限。",
                    kSettingsTitle, MB_OK | MB_ICONERROR);
    }
}

std::wstring ConversionDisplayName(ChineseConversion conversion) {
    switch (conversion) {
    case ChineseConversion::OpenCCStandard: return L"OpenCC 标准繁体";
    case ChineseConversion::Taiwan: return L"台灣正體";
    case ChineseConversion::HongKong: return L"香港繁體";
    case ChineseConversion::TaiwanPhrases: return L"台灣正體(轉常用詞彙)";
    default: return L"不转换";
    }
}

std::vector<std::wstring> PreviewCandidates(ChineseConversion conversion) {
    if (conversion != ChineseConversion::None) {
        return {L"您好", L"妳好", L"擬好", L"年號", L"念好", L"廿號", L"拈花", L"鮎魚", L"蔫了"};
    }
    return {L"您好", L"你好", L"拟好", L"年号", L"念好", L"廿号", L"拈花", L"鲇鱼", L"蔫了"};
}

} // namespace

struct SettingsWindow::Impl {
    enum { GeneralPanel, AppearancePanel, FuzzyPanel, AdvancedPanel, AboutPanel };

    HINSTANCE instance = nullptr;
    HWND hwnd = nullptr;
    HWND parent = nullptr;
    SettingsWindowCallbacks callbacks;
    ImeSettings settings;
    ImeSettings original;
    ThemePalette theme;
    UINT dpi = 96;

    HFONT fontBody = nullptr;
    HFONT fontBold = nullptr;
    HFONT fontSmall = nullptr;
    HFONT fontTiny = nullptr;
    HFONT fontTitle = nullptr;
    HFONT fontPageTitle = nullptr;
    HICON titleIcon = nullptr;
    IStream* avatarStream = nullptr;
    std::unique_ptr<Gdiplus::Image> avatarImage;

    HDC memDc = nullptr;
    HBITMAP memBitmap = nullptr;
    HGDIOBJ oldMemBitmap = nullptr;
    SIZE memSize{};

    std::vector<UiControl> controls;
    std::vector<std::wstring> fonts;
    std::vector<std::wstring> popupItems;
    std::vector<RECT> popupItemRects;

    int panel = GeneralPanel;
    int selectedSkin = PinyinSettings::SKIN_COUNT - 1;
    int hoverId = 0;
    int pressedId = 0;
    int focusId = NavGeneral;
    int openDropdownId = 0;
    int dropdownOffset = 0;
    int dropdownCursor = 0;
    int pressedDropdownIndex = -1;
    POINT mousePt{-1, -1};
    bool trackingMouse = false;
    bool closeHover = false;
    bool closePressed = false;
    bool dirty = false;

    RECT closeRect{};
    RECT popupRect{};
    RECT previewBoardRect{};
    CandidateRenderLayout previewLayout{};
    POINT previewOrigin{};
    std::wstring statusText = L"设置已自动保存";
    COLORREF statusColor = RGB(47, 132, 78);

    explicit Impl(HINSTANCE hInst, HWND owner, SettingsWindowCallbacks cb)
        : instance(hInst), parent(owner), callbacks(std::move(cb)) {
        settings = g_settings;
        original = g_settings;
        fonts = EnumSystemFonts();
        if (fonts.empty()) fonts.push_back(L"Microsoft YaHei UI");
        if (std::find(fonts.begin(), fonts.end(), settings.fontName) == fonts.end()) {
            fonts.insert(fonts.begin(), settings.fontName);
        }
        selectedSkin = FindMatchingSkin();
        focusId = NavGeneral;
    }

    ~Impl() {
        ReleaseResources();
    }

    int FindMatchingSkin() const {
        for (int i = 0; i < PinyinSettings::SKIN_COUNT; ++i) {
            const auto& skin = PinyinSettings::skins[i];
            if (skin.bg == settings.bgColor && skin.border == settings.borderColor &&
                skin.text == settings.textColor && skin.index == settings.indexColor &&
                skin.input == settings.inputColor) {
                return i;
            }
        }
        return -1;
    }

    void ReleaseAvatar() {
        avatarImage.reset();
        if (avatarStream) {
            avatarStream->Release();
            avatarStream = nullptr;
        }
    }

    void LoadAvatar() {
        ReleaseAvatar();
        HRSRC resource = FindResourceW(instance, MAKEINTRESOURCEW(IDR_ABOUT_AVATAR), RT_RCDATA);
        if (!resource) return;
        const DWORD size = SizeofResource(instance, resource);
        HGLOBAL data = LoadResource(instance, resource);
        const void* bytes = data ? LockResource(data) : nullptr;
        if (!bytes || size == 0) return;

        HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, size);
        if (!memory) return;
        void* destination = GlobalLock(memory);
        if (!destination) {
            GlobalFree(memory);
            return;
        }
        memcpy(destination, bytes, size);
        GlobalUnlock(memory);
        if (FAILED(CreateStreamOnHGlobal(memory, TRUE, &avatarStream))) {
            GlobalFree(memory);
            return;
        }

        auto image = std::make_unique<Gdiplus::Image>(avatarStream, FALSE);
        if (image->GetLastStatus() != Gdiplus::Ok) {
            ReleaseAvatar();
            return;
        }
        avatarImage = std::move(image);
    }

    void RecreateResources() {
        ReleaseResources();
        fontBody = CreateUiFont(13, FW_NORMAL, dpi);
        fontBold = CreateUiFont(13, FW_SEMIBOLD, dpi);
        fontSmall = CreateUiFont(11, FW_NORMAL, dpi);
        fontTiny = CreateUiFont(10, FW_NORMAL, dpi);
        fontTitle = CreateUiFont(16, FW_SEMIBOLD, dpi);
        fontPageTitle = CreateUiFont(21, FW_SEMIBOLD, dpi);
        titleIcon = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(IDI_APP_ICON),
            IMAGE_ICON, S(26, dpi), S(26, dpi), LR_DEFAULTCOLOR));
        LoadAvatar();
    }

    void ReleaseResources() {
        ReleaseAvatar();
        if (titleIcon) {
            DestroyIcon(titleIcon);
            titleIcon = nullptr;
        }
        if (memDc) {
            if (oldMemBitmap) SelectObject(memDc, oldMemBitmap);
            DeleteDC(memDc);
        }
        memDc = nullptr;
        oldMemBitmap = nullptr;
        if (memBitmap) DeleteObject(memBitmap);
        memBitmap = nullptr;
        memSize = {};
        if (fontBody) DeleteObject(fontBody);
        if (fontBold) DeleteObject(fontBold);
        if (fontSmall) DeleteObject(fontSmall);
        if (fontTiny) DeleteObject(fontTiny);
        if (fontTitle) DeleteObject(fontTitle);
        if (fontPageTitle) DeleteObject(fontPageTitle);
        fontBody = fontBold = fontSmall = fontTiny = fontTitle = fontPageTitle = nullptr;
    }

    void EnsureBackBuffer(HDC reference, int width, int height) {
        if (width <= 0 || height <= 0) return;
        if (memDc && memBitmap && memSize.cx == width && memSize.cy == height) return;
        if (memDc) {
            if (oldMemBitmap) SelectObject(memDc, oldMemBitmap);
            DeleteDC(memDc);
            memDc = nullptr;
            oldMemBitmap = nullptr;
        }
        if (memBitmap) {
            DeleteObject(memBitmap);
            memBitmap = nullptr;
        }
        memDc = CreateCompatibleDC(reference);
        memBitmap = CreateCompatibleBitmap(reference, width, height);
        if (!memDc || !memBitmap) {
            if (memDc) DeleteDC(memDc);
            if (memBitmap) DeleteObject(memBitmap);
            memDc = nullptr;
            memBitmap = nullptr;
            return;
        }
        oldMemBitmap = SelectObject(memDc, memBitmap);
        memSize = SIZE{width, height};
    }

    UiControl* FindControl(UiId id) {
        auto it = std::find_if(controls.begin(), controls.end(),
                               [id](const UiControl& control) { return control.id == id; });
        return it == controls.end() ? nullptr : &*it;
    }

    const UiControl* FindControl(UiId id) const {
        auto it = std::find_if(controls.begin(), controls.end(),
                               [id](const UiControl& control) { return control.id == id; });
        return it == controls.end() ? nullptr : &*it;
    }

    void AddControl(UiId id, UiKind kind, const RECT& rect, int ownerPanel, bool disabled = false) {
        controls.push_back(UiControl{id, kind, rect, ownerPanel, disabled});
    }

    void BuildLayout() {
        controls.clear();
        const int width = S(720, dpi);
        const int height = S(520, dpi);
        closeRect = MakeRect(680, 10, 708, 38, dpi);

        const int navXs[] = {16, 16, 16, 16, 16};
        const int navYs[] = {80, 130, 180, 230, 280};
        const UiId navIds[] = {NavGeneral, NavAppearance, NavFuzzy, NavAdvanced, NavAbout};
        for (int i = 0; i < 5; ++i) {
            AddControl(navIds[i], UiKind::Nav,
                       MakeRect(navXs[i], navYs[i], navXs[i] + 140, navYs[i] + 40, dpi), -1);
        }

        const RECT content = MakeRect(188, 56, 704, 472, dpi);
        if (panel == GeneralPanel) {
            AddControl(InputModeControl, UiKind::Segment,
                       MakeRect(468, 142, 632, 174, dpi), panel);
            AddControl(DoubleSchemeControl, UiKind::Combo,
                       MakeRect(468, 184, 632, 216, dpi), panel,
                       settings.inputMode != InputMode::DoublePinyin);
            AddControl(CandidateCountControl, UiKind::Combo,
                       MakeRect(498, 282, 632, 312, dpi), panel);
            AddControl(ToggleHotkeyControl, UiKind::Combo,
                       MakeRect(442, 318, 632, 348, dpi), panel);
            AddControl(ConversionControl, UiKind::Combo,
                       MakeRect(284, 358, 456, 390, dpi), panel);
            AddControl(ChinesePunctuationControl, UiKind::Switch,
                       MakeRect(476, 358, 660, 390, dpi), panel);
            AddControl(MixedChineseEnglishControl, UiKind::Switch,
                       MakeRect(224, 398, 452, 426, dpi), panel);
        } else if (panel == AppearancePanel) {
            AddControl(SkinControl, UiKind::Combo,
                       MakeRect(254, 278, 414, 308, dpi), panel);
            AddControl(CustomColorControl, UiKind::ColorButton,
                       MakeRect(422, 278, 570, 308, dpi), panel);
            AddControl(FontNameControl, UiKind::Combo,
                       MakeRect(250, 314, 430, 344, dpi), panel);
            AddControl(FontSizeControl, UiKind::Combo,
                       MakeRect(478, 314, 566, 344, dpi), panel);
            AddControl(ManageDictionaryControl, UiKind::Button,
                       MakeRect(578, 278, 668, 308, dpi), panel);
            AddControl(ShowGearControl, UiKind::Switch,
                       MakeRect(224, 350, 354, 380, dpi), panel);
            AddControl(RoundedCornerControl, UiKind::Switch,
                       MakeRect(366, 350, 496, 380, dpi), panel);
            AddControl(VerticalLayoutControl, UiKind::Switch,
                       MakeRect(508, 350, 658, 380, dpi), panel);
        } else if (panel == FuzzyPanel) {
            AddControl(FuzzySelectAllControl, UiKind::Button,
                       MakeRect(520, 114, 580, 142, dpi), panel);
            AddControl(FuzzyClearAllControl, UiKind::Button,
                       MakeRect(588, 114, 648, 142, dpi), panel);
            AddControl(FuzzyZControl, UiKind::Switch,
                       MakeRect(224, 142, 368, 170, dpi), panel);
            AddControl(FuzzyCControl, UiKind::Switch,
                       MakeRect(386, 142, 530, 170, dpi), panel);
            AddControl(FuzzySControl, UiKind::Switch,
                       MakeRect(224, 172, 368, 200, dpi), panel);
            AddControl(FuzzyNControl, UiKind::Switch,
                       MakeRect(386, 172, 530, 200, dpi), panel);
            AddControl(FuzzyRControl, UiKind::Switch,
                       MakeRect(224, 202, 368, 230, dpi), panel);
            AddControl(FuzzyAnAngControl, UiKind::Switch,
                       MakeRect(386, 202, 530, 230, dpi), panel);
            AddControl(FuzzyEnControl, UiKind::Switch,
                       MakeRect(224, 232, 368, 260, dpi), panel);
            AddControl(FuzzyInControl, UiKind::Switch,
                       MakeRect(386, 232, 530, 260, dpi), panel);
            AddControl(FuzzyFControl, UiKind::Switch,
                       MakeRect(224, 260, 368, 288, dpi), panel);
            AddControl(FuzzyHuangWangControl, UiKind::Switch,
                       MakeRect(386, 260, 530, 288, dpi), panel);
            AddControl(PageUpDownControl, UiKind::Switch,
                       MakeRect(224, 320, 396, 350, dpi), panel);
            AddControl(PageCommaPeriodControl, UiKind::Switch,
                       MakeRect(406, 320, 578, 350, dpi), panel);
            AddControl(PageMinusEqualsControl, UiKind::Switch,
                       MakeRect(224, 352, 396, 382, dpi), panel);
            AddControl(PageBracketControl, UiKind::Switch,
                       MakeRect(406, 352, 578, 382, dpi), panel);
            AddControl(PageTabControl, UiKind::Switch,
                       MakeRect(224, 384, 396, 414, dpi), panel);
        } else if (panel == AdvancedPanel) {
            const bool performanceDisabled = !settings.highSpeedDegradationEnabled;
            AddControl(HighSpeedEnabledControl, UiKind::Switch,
                       MakeRect(320, 256, 492, 284, dpi), panel);
            AddControl(HighSpeedLengthControl, UiKind::Combo,
                       MakeRect(332, 286, 454, 312, dpi), panel, performanceDisabled);
            AddControl(HighSpeedWindowControl, UiKind::Combo,
                       MakeRect(550, 286, 668, 312, dpi), panel, performanceDisabled);
            AddControl(HighSpeedInputDecisionControl, UiKind::Combo,
                       MakeRect(332, 316, 454, 342, dpi), panel, performanceDisabled);
            AddControl(HighSpeedBackspaceDecisionControl, UiKind::Combo,
                       MakeRect(550, 316, 668, 342, dpi), panel, performanceDisabled);
            AddControl(HighSpeedFrequencyControl, UiKind::Combo,
                       MakeRect(332, 346, 454, 372, dpi), panel, performanceDisabled);
            AddControl(HighSpeedBackspaceFrequencyControl, UiKind::Combo,
                       MakeRect(550, 346, 668, 372, dpi), panel, performanceDisabled);
            AddControl(HighSpeedInputResumeControl, UiKind::Combo,
                       MakeRect(332, 376, 454, 402, dpi), panel, performanceDisabled);
            AddControl(HighSpeedBackspaceResumeControl, UiKind::Combo,
                       MakeRect(550, 376, 668, 402, dpi), panel, performanceDisabled);
            AddControl(OpenKeyboardSettingsControl, UiKind::PrimaryButton,
                       MakeRect(486, 166, 658, 202, dpi), panel);
            AddControl(UninstallApplicationControl, UiKind::DangerButton,
                       MakeRect(486, 206, 658, 238, dpi), panel);
        } else {
            AddControl(AboutAuthorControl, UiKind::Link,
                       MakeRect(330, 236, 562, 258, dpi), panel);
            AddControl(AboutProjectControl, UiKind::Link,
                       MakeRect(292, 276, 632, 300, dpi), panel);
        }

        AddControl(RestoreDefaultsControl, UiKind::Button,
                   MakeRect(578, 447, 696, 473, dpi), -1);

        const bool focusExists = std::any_of(controls.begin(), controls.end(),
            [this](const UiControl& control) { return control.id == focusId; });
        if (!focusExists) focusId = NavGeneral + panel;
        HRGN region = CreateRoundRectRgn(0, 0, width + 1, height + 1,
                                         S(14, dpi) * 2, S(14, dpi) * 2);
        if (region && !SetWindowRgn(hwnd, region, TRUE)) DeleteObject(region);
    }

    RECT CardRect(int left, int top, int right, int bottom) const {
        return MakeRect(left, top, right, bottom, dpi);
    }

    void DrawCard(HDC hdc, const RECT& rect, int radius = 10) {
        Graphics graphics(hdc);
        graphics.SetSmoothingMode(SmoothingModeAntiAlias);
        FillRoundRect(graphics, rect, S(radius, dpi), theme.group);
        StrokeRoundRect(graphics, rect, S(radius, dpi), theme.border, S(1, dpi));
    }

    void DrawSectionHeader(HDC hdc, const std::wstring& title, const std::wstring& subtitle) {
        RECT titleRect = MakeRect(208, 64, 650, 86, dpi);
        DrawTextLine(hdc, title, titleRect, fontPageTitle, theme.text,
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        RECT subtitleRect = MakeRect(209, 84, 650, 104, dpi);
        DrawTextLine(hdc, subtitle, subtitleRect, fontSmall, theme.muted,
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }

    void DrawNav(HDC hdc) {
        const wchar_t* labels[] = {L"常规输入", L"外观与词库", L"模糊音与翻页", L"教程", L"关于"};
        const wchar_t* icons[] = {L"1", L"2", L"3", L"4", L"5"};
        const UiId ids[] = {NavGeneral, NavAppearance, NavFuzzy, NavAdvanced, NavAbout};
        for (int i = 0; i < 5; ++i) {
            const UiControl* control = FindControl(ids[i]);
            if (!control) continue;
            const bool selected = panel == i;
            const bool hovered = hoverId == ids[i];
            RECT item = control->rect;
            if (selected || hovered) {
                Graphics graphics(hdc);
                graphics.SetSmoothingMode(SmoothingModeAntiAlias);
                FillRoundRect(graphics, item, S(8, dpi),
                              selected ? theme.accentSoft : MixColor(theme.sidebar, theme.accentSoft, 35));
            }
            if (selected) {
                RECT bar{S(16, dpi), item.top + S(9, dpi), S(20, dpi), item.bottom - S(9, dpi)};
                Graphics graphics(hdc);
                FillRoundRect(graphics, bar, S(2, dpi), theme.accent);
                FillCircle(graphics, RECT{S(31, dpi), item.top + S(10, dpi),
                                          S(55, dpi), item.top + S(34, dpi)}, theme.accentSoft);
            }
            RECT iconRect{S(31, dpi), item.top + S(10, dpi), S(55, dpi), item.top + S(34, dpi)};
            DrawTextLine(hdc, icons[i], iconRect, fontSmall, selected ? theme.accent : theme.muted,
                         DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            RECT labelRect{S(56, dpi), item.top, item.right - S(4, dpi), item.bottom};
            DrawTextLine(hdc, labels[i], labelRect, selected ? fontBold : fontBody,
                         selected ? theme.accent : theme.text,
                         DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            if (focusId == ids[i]) {
                RECT focus = item;
                InflateRect(&focus, -S(3, dpi), -S(3, dpi));
                DrawFocusRect(hdc, &focus);
            }
        }
    }

    std::wstring ComboValue(UiId id) const {
        switch (id) {
        case DoubleSchemeControl:
            return doublePinyinSchemeDisplayName(settings.doublePinyinScheme);
        case CandidateCountControl:
            return std::to_wstring(settings.candidateCount);
        case ToggleHotkeyControl:
            return VkHotkeyText(settings.toggleHotkey, settings.toggleModifier);
        case ConversionControl:
            return ConversionDisplayName(settings.conversion);
        case SkinControl:
            if (selectedSkin >= 0 && selectedSkin < PinyinSettings::SKIN_COUNT) {
                return PinyinSettings::skins[selectedSkin].name;
            }
            return L"自定义";
        case FontNameControl:
            return settings.fontName;
        case FontSizeControl:
            return std::to_wstring(settings.fontSize) + L" px";
        case HighSpeedLengthControl:
            return std::to_wstring(settings.highSpeedLengthThreshold) + L" 字符";
        case HighSpeedWindowControl:
            return std::to_wstring(settings.highSpeedWindowSize) + L" 次";
        case HighSpeedInputDecisionControl:
            return std::to_wstring(settings.highSpeedInputDecisionCount) + L" 次";
        case HighSpeedBackspaceDecisionControl:
            return std::to_wstring(settings.highSpeedBackspaceDecisionCount) + L" 次";
        case HighSpeedFrequencyControl:
            return std::to_wstring(settings.highSpeedFrequencyThresholdMs) + L" ms";
        case HighSpeedBackspaceFrequencyControl:
            return std::to_wstring(settings.highSpeedBackspaceFrequencyThresholdMs) + L" ms";
        case HighSpeedInputResumeControl:
            return std::to_wstring(settings.highSpeedInputResumeDelayMs) + L" ms";
        case HighSpeedBackspaceResumeControl:
            return std::to_wstring(settings.highSpeedBackspaceResumeDelayMs) + L" ms";
        default:
            return L"";
        }
    }

    std::vector<std::wstring> ComboItems(UiId id) const {
        std::vector<std::wstring> result;
        if (id == DoubleSchemeControl) {
            for (size_t i = 0; i < kDoublePinyinSchemeCount; ++i) {
                result.emplace_back(kDoublePinyinSchemes[i].displayName);
            }
        } else if (id == CandidateCountControl) {
            for (int n = 3; n <= 9; ++n) result.push_back(std::to_wstring(n));
        } else if (id == ToggleHotkeyControl) {
            result = {L"Shift", L"Ctrl + Shift", L"Alt + Shift"};
        } else if (id == ConversionControl) {
            result = {L"不转换", L"OpenCC 标准繁体", L"台灣正體", L"香港繁體",
                      L"台灣正體(轉常用詞彙)"};
        } else if (id == SkinControl) {
            for (int i = 0; i < PinyinSettings::SKIN_COUNT; ++i) {
                result.emplace_back(PinyinSettings::skins[i].name);
            }
        } else if (id == FontNameControl) {
            result = fonts;
        } else if (id == FontSizeControl) {
            for (int size = 12; size <= 36; ++size) result.push_back(std::to_wstring(size) + L" px");
        } else if (id == HighSpeedLengthControl) {
            for (int value = 4; value <= 32; ++value)
                result.push_back(std::to_wstring(value) + L" 字符");
        } else if (id == HighSpeedWindowControl) {
            for (int value = 2; value <= 12; ++value)
                result.push_back(std::to_wstring(value) + L" 次");
        } else if (id == HighSpeedInputDecisionControl ||
                   id == HighSpeedBackspaceDecisionControl) {
            const int window = std::clamp(settings.highSpeedWindowSize, 2, 12);
            for (int value = 1; value <= window; ++value)
                result.push_back(std::to_wstring(value) + L" 次");
        } else if (id == HighSpeedFrequencyControl ||
                   id == HighSpeedBackspaceFrequencyControl) {
            for (int value = 20; value <= 200; value += 5)
                result.push_back(std::to_wstring(value) + L" ms");
        } else if (id == HighSpeedInputResumeControl) {
            for (int value = 40; value <= 300; value += 10)
                result.push_back(std::to_wstring(value) + L" ms");
        } else if (id == HighSpeedBackspaceResumeControl) {
            for (int value = 60; value <= 400; value += 10)
                result.push_back(std::to_wstring(value) + L" ms");
        }
        return result;
    }

    int ComboSelectedIndex(UiId id) const {
        switch (id) {
        case DoubleSchemeControl:
            return static_cast<int>(settings.doublePinyinScheme);
        case CandidateCountControl:
            return std::clamp(settings.candidateCount, 3, 9) - 3;
        case ToggleHotkeyControl:
            return HotkeyIndex(settings.toggleHotkey, settings.toggleModifier);
        case ConversionControl:
            return static_cast<int>(settings.conversion);
        case SkinControl:
            return selectedSkin;
        case FontNameControl: {
            auto it = std::find(fonts.begin(), fonts.end(), settings.fontName);
            return it == fonts.end() ? 0 : static_cast<int>(it - fonts.begin());
        }
        case FontSizeControl:
            return std::clamp(settings.fontSize, 12, 36) - 12;
        case HighSpeedLengthControl:
            return std::clamp(settings.highSpeedLengthThreshold, 4, 32) - 4;
        case HighSpeedWindowControl:
            return std::clamp(settings.highSpeedWindowSize, 2, 12) - 2;
        case HighSpeedInputDecisionControl:
            return std::clamp(settings.highSpeedInputDecisionCount, 1,
                              std::clamp(settings.highSpeedWindowSize, 2, 12)) - 1;
        case HighSpeedBackspaceDecisionControl:
            return std::clamp(settings.highSpeedBackspaceDecisionCount, 1,
                              std::clamp(settings.highSpeedWindowSize, 2, 12)) - 1;
        case HighSpeedFrequencyControl:
            return (std::clamp(settings.highSpeedFrequencyThresholdMs, 20, 200) - 20) / 5;
        case HighSpeedBackspaceFrequencyControl:
            return (std::clamp(settings.highSpeedBackspaceFrequencyThresholdMs, 20, 200) - 20) / 5;
        case HighSpeedInputResumeControl:
            return (std::clamp(settings.highSpeedInputResumeDelayMs, 40, 300) - 40) / 10;
        case HighSpeedBackspaceResumeControl:
            return (std::clamp(settings.highSpeedBackspaceResumeDelayMs, 60, 400) - 60) / 10;
        default:
            return 0;
        }
    }

    bool IsSwitchOn(UiId id) const {
        switch (id) {
        case VerticalLayoutControl: return settings.verticalLayout;
        case ChinesePunctuationControl: return settings.chinesePunctuation;
        case MixedChineseEnglishControl: return settings.mixedChineseEnglishInput;
        case ShowGearControl: return settings.showSettingsGear;
        case RoundedCornerControl: return settings.roundedCorner;
        case FuzzyZControl: return settings.fuzzyZ_Zh;
        case FuzzyCControl: return settings.fuzzyC_Ch;
        case FuzzySControl: return settings.fuzzyS_Sh;
        case FuzzyNControl: return settings.fuzzyN_L;
        case FuzzyFControl: return settings.fuzzyF_H;
        case FuzzyRControl: return settings.fuzzyR_L;
        case FuzzyAnAngControl: return settings.fuzzyAn_Ang;
        case FuzzyEnControl: return settings.fuzzyEn_Eng;
        case FuzzyInControl: return settings.fuzzyIn_Ing;
        case FuzzyHuangWangControl: return settings.fuzzyHuang_Wang;
        case PageUpDownControl: return settings.enablePageUpDown;
        case PageMinusEqualsControl: return settings.enableMinusEqualsPage;
        case PageCommaPeriodControl: return settings.enableCommaPeriodPage;
        case PageTabControl: return settings.enableTabPage;
        case PageBracketControl: return settings.enableBracketPage;
        case HighSpeedEnabledControl: return settings.highSpeedDegradationEnabled;
        default: return false;
        }
    }

    void SetSwitch(UiId id, bool value) {
        switch (id) {
        case VerticalLayoutControl: settings.verticalLayout = value; break;
        case ChinesePunctuationControl: settings.chinesePunctuation = value; break;
        case MixedChineseEnglishControl: settings.mixedChineseEnglishInput = value; break;
        case ShowGearControl: settings.showSettingsGear = value; break;
        case RoundedCornerControl: settings.roundedCorner = value; break;
        case FuzzyZControl: settings.fuzzyZ_Zh = value; break;
        case FuzzyCControl: settings.fuzzyC_Ch = value; break;
        case FuzzySControl: settings.fuzzyS_Sh = value; break;
        case FuzzyNControl: settings.fuzzyN_L = value; break;
        case FuzzyFControl: settings.fuzzyF_H = value; break;
        case FuzzyRControl: settings.fuzzyR_L = value; break;
        case FuzzyAnAngControl: settings.fuzzyAn_Ang = value; break;
        case FuzzyEnControl: settings.fuzzyEn_Eng = value; break;
        case FuzzyInControl: settings.fuzzyIn_Ing = value; break;
        case FuzzyHuangWangControl: settings.fuzzyHuang_Wang = value; break;
        case PageUpDownControl: settings.enablePageUpDown = value; break;
        case PageMinusEqualsControl: settings.enableMinusEqualsPage = value; break;
        case PageCommaPeriodControl: settings.enableCommaPeriodPage = value; break;
        case PageTabControl: settings.enableTabPage = value; break;
        case PageBracketControl: settings.enableBracketPage = value; break;
        case HighSpeedEnabledControl: settings.highSpeedDegradationEnabled = value; break;
        default: break;
        }
    }

    std::wstring SwitchLabel(UiId id) const {
        switch (id) {
        case VerticalLayoutControl: return L"竖排候选框";
        case ChinesePunctuationControl: return L"中文标点";
        case MixedChineseEnglishControl: return L"中英文混合输入";
        case ShowGearControl: return L"显示设置齿轮";
        case RoundedCornerControl: return L"圆角候选框";
        case FuzzyZControl: return L"z ↔ zh";
        case FuzzyCControl: return L"c ↔ ch";
        case FuzzySControl: return L"s ↔ sh";
        case FuzzyNControl: return L"l ↔ n";
        case FuzzyFControl: return L"h ↔ f";
        case FuzzyRControl: return L"r ↔ l";
        case FuzzyAnAngControl: return L"an ↔ ang";
        case FuzzyEnControl: return L"en ↔ eng";
        case FuzzyInControl: return L"in ↔ ing";
        case FuzzyHuangWangControl: return L"huang ↔ wang";
        case PageUpDownControl: return L"PgUp / PgDn";
        case PageMinusEqualsControl: return L"- / =";
        case PageCommaPeriodControl: return L", / .";
        case PageTabControl: return L"Tab / Shift+Tab";
        case PageBracketControl: return L"[ / ]";
        case HighSpeedEnabledControl: return L"高速连续输入降级";
        default: return L"";
        }
    }

    void DrawSwitch(HDC hdc, const UiControl& control) {
        const bool checked = IsSwitchOn(control.id);
        const bool hovered = hoverId == control.id;
        const bool focused = focusId == control.id;
        COLORREF labelColor = control.disabled ? theme.muted : theme.text;

        const std::wstring label = SwitchLabel(control.id);
        HGDIOBJ oldFont = SelectObject(hdc, fontBody);
        SIZE labelSize{};
        GetTextExtentPoint32W(hdc, label.c_str(), static_cast<int>(label.size()), &labelSize);
        SelectObject(hdc, oldFont);

        const int trackWidth = S(37, dpi);
        const int trackGap = S(10, dpi);
        const int controlLeft = static_cast<int>(control.rect.left);
        const int maxTrackLeft = static_cast<int>(control.rect.right) - trackWidth;
        const int preferredTrackLeft = controlLeft + labelSize.cx + trackGap;
        const int trackLeft = std::clamp(preferredTrackLeft, controlLeft, maxTrackLeft);

        RECT labelRect = control.rect;
        labelRect.right = std::max<int>(static_cast<int>(labelRect.left),
                                        trackLeft - S(6, dpi));
        DrawTextLine(hdc, label, labelRect, fontBody, labelColor,
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

        RECT track{trackLeft, control.rect.top + S(7, dpi),
                   trackLeft + trackWidth, control.rect.top + S(27, dpi)};
        COLORREF trackColor = checked
            ? (hovered ? theme.accentHover : theme.accent)
            : (hovered ? theme.borderStrong : RGB(202, 210, 203));
        if (control.disabled) trackColor = RGB(218, 224, 218);
        {
            Graphics graphics(hdc);
            graphics.SetSmoothingMode(SmoothingModeAntiAlias);
            FillRoundRect(graphics, track, (track.bottom - track.top) / 2, trackColor);
            int knobSize = S(14, dpi);
            int knobX = checked ? track.right - knobSize - S(3, dpi) : track.left + S(3, dpi);
            RECT knob{knobX, track.top + S(3, dpi), knobX + knobSize, track.top + S(3, dpi) + knobSize};
            FillCircle(graphics, knob, RGB(255, 255, 255));
        }
        if (focused) {
            RECT focus{control.rect.left, control.rect.top + S(3, dpi),
                       track.right + S(3, dpi), control.rect.bottom - S(3, dpi)};
            DrawFocusRect(hdc, &focus);
        }
    }

    void DrawSegment(HDC hdc, const UiControl& control) {
        RECT outer = control.rect;
        {
            Graphics graphics(hdc);
            graphics.SetSmoothingMode(SmoothingModeAntiAlias);
            FillRoundRect(graphics, outer, S(7, dpi), RGB(241, 245, 240));
            StrokeRoundRect(graphics, outer, S(7, dpi), theme.border, S(1, dpi));
        }
        const bool doubleInput = settings.inputMode == InputMode::DoublePinyin;
        const wchar_t* labels[] = {L"全拼", L"双拼"};
        int mid = (outer.left + outer.right) / 2;
        for (int i = 0; i < 2; ++i) {
            RECT segment{i == 0 ? outer.left : mid, outer.top, i == 0 ? mid : outer.right, outer.bottom};
            const bool selected = (i == 1) == doubleInput;
            if (selected) {
                RECT fill = segment;
                InflateRect(&fill, -S(2, dpi), -S(2, dpi));
                Graphics graphics(hdc);
                FillRoundRect(graphics, fill, S(5, dpi), theme.accentSoft);
            }
            DrawTextLine(hdc, labels[i], segment, selected ? fontBold : fontBody,
                         selected ? theme.accent : theme.muted,
                         DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
        if (focusId == control.id) {
            RECT focus = outer;
            InflateRect(&focus, -S(3, dpi), -S(3, dpi));
            DrawFocusRect(hdc, &focus);
        }
    }

    void DrawCombo(HDC hdc, const UiControl& control) {
        RECT rect = control.rect;
        const bool hovered = hoverId == control.id && !control.disabled;
        COLORREF fill = control.disabled ? RGB(243, 246, 242) : RGB(255, 255, 255);
        COLORREF border = control.disabled ? theme.border : (hovered ? theme.accent : theme.borderStrong);
        {
            Graphics graphics(hdc);
            graphics.SetSmoothingMode(SmoothingModeAntiAlias);
            FillRoundRect(graphics, rect, S(6, dpi), fill);
            StrokeRoundRect(graphics, rect, S(6, dpi), border, S(1, dpi));
        }
        RECT textRect = rect;
        textRect.left += S(10, dpi);
        textRect.right -= S(28, dpi);
        DrawTextLine(hdc, ComboValue(control.id), textRect,
                     hovered ? fontBold : fontBody,
                     control.disabled ? theme.muted : theme.text,
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

        const int cx = rect.right - S(15, dpi);
        const int cy = (rect.top + rect.bottom) / 2;
        Graphics graphics(hdc);
        Pen pen(ToColor(control.disabled ? theme.muted : theme.accent), static_cast<REAL>(S(1, dpi)));
        graphics.DrawLine(&pen, cx - S(4, dpi), cy - S(2, dpi), cx, cy + S(2, dpi));
        graphics.DrawLine(&pen, cx, cy + S(2, dpi), cx + S(4, dpi), cy - S(2, dpi));
        if (focusId == control.id) {
            RECT focus = rect;
            InflateRect(&focus, -S(3, dpi), -S(3, dpi));
            DrawFocusRect(hdc, &focus);
        }
    }

    void DrawButton(HDC hdc, const UiControl& control) {
        RECT rect = control.rect;
        const bool hovered = hoverId == control.id;
        const bool pressed = pressedId == control.id;
        const bool primary = control.kind == UiKind::PrimaryButton;
        const bool danger = control.kind == UiKind::DangerButton;
        const bool solidDanger = control.id == UninstallApplicationControl;
        COLORREF fill = primary ? theme.accent :
            solidDanger ? theme.danger : danger ? theme.dangerSoft : RGB(255, 255, 255);
        COLORREF border = primary ? theme.accent :
            solidDanger ? theme.danger : danger ? RGB(226, 178, 178) : theme.borderStrong;
        COLORREF text = primary || solidDanger ? RGB(255, 255, 255) : danger ? theme.danger : theme.text;
        if (hovered) {
            fill = primary ? theme.accentHover :
                solidDanger ? MixColor(theme.danger, RGB(255, 255, 255), 12) :
                danger ? RGB(252, 227, 227) : RGB(247, 251, 247);
        }
        if (pressed) {
            fill = MixColor(fill, RGB(0, 0, 0), 10);
            OffsetRect(&rect, 0, S(1, dpi));
        }
        {
            Graphics graphics(hdc);
            graphics.SetSmoothingMode(SmoothingModeAntiAlias);
            FillRoundRect(graphics, rect, S(7, dpi), fill);
            StrokeRoundRect(graphics, rect, S(7, dpi), border, S(1, dpi));
        }
        DrawTextLine(hdc, control.id == RestoreDefaultsControl ? L"恢复默认" :
                          control.id == ManageDictionaryControl ? L"用户词典" :
                          control.id == FuzzySelectAllControl ? L"全选" :
                          control.id == FuzzyClearAllControl ? L"清空" :
                          control.id == OpenKeyboardSettingsControl ? L"打开键盘设置" :
                          control.id == UninstallApplicationControl ? L"卸载此输入法" : L"",
                     rect, fontBold, text, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        if (focusId == control.id) {
            RECT focus = rect;
            InflateRect(&focus, -S(3, dpi), -S(3, dpi));
            DrawFocusRect(hdc, &focus);
        }
    }

    void DrawColorButton(HDC hdc, const UiControl& control) {
        RECT rect = control.rect;
        const bool hovered = hoverId == control.id;
        {
            Graphics graphics(hdc);
            graphics.SetSmoothingMode(SmoothingModeAntiAlias);
            FillRoundRect(graphics, rect, S(6, dpi), RGB(255, 255, 255));
            StrokeRoundRect(graphics, rect, S(6, dpi),
                            hovered ? theme.accent : theme.borderStrong, S(1, dpi));
            RECT swatch{rect.left + S(8, dpi), rect.top + S(6, dpi),
                        rect.left + S(27, dpi), rect.top + S(26, dpi)};
            FillRoundRect(graphics, swatch, S(5, dpi), settings.inputColor);
            StrokeRoundRect(graphics, swatch, S(5, dpi), settings.borderColor, S(1, dpi));
        }
        RECT textRect = rect;
        textRect.left += S(35, dpi);
        textRect.right -= S(6, dpi);
        DrawTextLine(hdc, L"自定义主色调", textRect, fontBody, theme.text,
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        if (focusId == control.id) {
            RECT focus = rect;
            InflateRect(&focus, -S(3, dpi), -S(3, dpi));
            DrawFocusRect(hdc, &focus);
        }
    }

    void DrawLink(HDC hdc, const UiControl& control) {
        RECT rect = control.rect;
        const bool hovered = hoverId == control.id;
        const bool focused = focusId == control.id;
        const std::wstring text = control.id == AboutAuthorControl
            ? L"github.com/whyb  ↗"
            : L"github.com/whyb/PinYinIME  ↗";
        const COLORREF color = hovered || focused ? theme.accentHover : theme.accent;
        DrawTextLine(hdc, text, rect, hovered ? fontBold : fontBody, color,
                     DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        if (hovered || focused) {
            Graphics graphics(hdc);
            Pen underline(ToColor(color), static_cast<REAL>(S(1, dpi)));
            const int y = rect.bottom - S(2, dpi);
            graphics.DrawLine(&underline, rect.left + S(34, dpi), y,
                              rect.right - S(34, dpi), y);
        }
        if (focused) {
            RECT focus = rect;
            InflateRect(&focus, -S(2, dpi), -S(2, dpi));
            DrawFocusRect(hdc, &focus);
        }
    }

    void DrawControl(HDC hdc, const UiControl& control) {
        switch (control.kind) {
        case UiKind::Segment: DrawSegment(hdc, control); break;
        case UiKind::Combo: DrawCombo(hdc, control); break;
        case UiKind::Switch: DrawSwitch(hdc, control); break;
        case UiKind::Button:
        case UiKind::PrimaryButton:
        case UiKind::DangerButton: DrawButton(hdc, control); break;
        case UiKind::ColorButton: DrawColorButton(hdc, control); break;
        case UiKind::Link: DrawLink(hdc, control); break;
        case UiKind::Nav: break;
        }
    }

    void DrawCheckerboard(HDC hdc) {
        RECT board = previewBoardRect;
        Graphics graphics(hdc);
        graphics.SetSmoothingMode(SmoothingModeAntiAlias);
        FillRoundRect(graphics, board, S(8, dpi), RGB(239, 242, 237));
        GraphicsPath clip;
        AddRoundRect(clip, board, S(8, dpi));
        graphics.SetClip(&clip);
        const int tile = S(9, dpi);
        SolidBrush a(ToColor(RGB(247, 249, 246)));
        SolidBrush b(ToColor(RGB(237, 241, 235)));
        for (int y = board.top; y < board.bottom; y += tile) {
            for (int x = board.left; x < board.right; x += tile) {
                const bool odd = ((x - board.left) / tile + (y - board.top) / tile) & 1;
                graphics.FillRectangle(odd ? &b : &a, x, y, tile, tile);
            }
        }
        graphics.ResetClip();
        StrokeRoundRect(graphics, board, S(8, dpi), theme.border, S(1, dpi));
    }

    void DrawCandidatePreview(HDC hdc) {
        RECT previewCard = MakeRect(208, 108, 684, 252, dpi);
        DrawCard(hdc, previewCard);
        DrawTextLine(hdc, L"候选词窗口实时预览", MakeRect(220, 114, 520, 136, dpi),
                     fontBold, theme.text, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DrawTextLine(hdc, L"所见即所得", MakeRect(552, 114, 670, 136, dpi),
                     fontTiny, theme.muted, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        previewBoardRect = MakeRect(220, 139, 672, 241, dpi);
        DrawCheckerboard(hdc);

        std::vector<std::wstring> samples = PreviewCandidates(settings.conversion);
        const int count = std::clamp(settings.candidateCount, 3, 9);
        samples.resize(static_cast<size_t>(count));
        CandidateRenderOptions options;
        options.settings = &settings;
        options.dpi = dpi;
        const int boardWidth = previewBoardRect.right - previewBoardRect.left;
        const int boardHeight = previewBoardRect.bottom - previewBoardRect.top;
        options.maxWidth = boardWidth - S(24, dpi);
        options.maxHeight = boardHeight - S(settings.verticalLayout ? 2 : 31, dpi);
        options.selectedIndex = 0;
        options.includeComposition = false;
        options.candidates = std::move(samples);
        options.showGear = settings.showSettingsGear;

        previewLayout = MeasureCandidateWindow(hdc, options);
        previewOrigin.x = previewBoardRect.left + (boardWidth - previewLayout.width) / 2;
        previewOrigin.y = previewBoardRect.top + S(settings.verticalLayout ? 2 : 7, dpi);
        DrawCandidateWindow(hdc, previewOrigin, options, previewLayout, true);

        if (!settings.verticalLayout) {
            RECT punctuationRect{previewBoardRect.left + S(10, dpi),
                                 previewBoardRect.bottom - S(20, dpi),
                                 previewBoardRect.right - S(10, dpi),
                                 previewBoardRect.bottom - S(4, dpi)};
            std::wstring punctuation = settings.chinesePunctuation
                ? L"中文标点：，。？！……"
                : L"English punctuation: , . ? ! ...";
            DrawTextLine(hdc, punctuation, punctuationRect, fontTiny, theme.muted,
                         DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        }
    }

    void DrawGeneralPanel(HDC hdc) {
        DrawSectionHeader(hdc, L"常规输入", L"配置输入方案、候选数量与基础语言行为");
        DrawCard(hdc, MakeRect(208, 112, 684, 240, dpi));
        DrawTextLine(hdc, L"输入方案", MakeRect(224, 120, 420, 142, dpi),
                     fontBold, theme.text, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DrawTextLine(hdc, L"输入方式", MakeRect(224, 142, 400, 174, dpi),
                     fontBody, theme.muted, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DrawTextLine(hdc, L"双拼方案", MakeRect(224, 184, 400, 216, dpi),
                     fontBody, settings.inputMode == InputMode::DoublePinyin ? theme.muted : RGB(160, 169, 160),
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DrawTextLine(hdc, settings.inputMode == InputMode::DoublePinyin
                          ? L"选中方案后立即生效"
                          : L"切换到“双拼”后可选",
                     MakeRect(430, 216, 632, 236, dpi), fontTiny, theme.muted,
                     DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

        DrawCard(hdc, MakeRect(208, 250, 684, 440, dpi));
        DrawTextLine(hdc, L"候选与语言", MakeRect(224, 258, 450, 280, dpi),
                     fontBold, theme.text, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DrawTextLine(hdc, L"候选词数量", MakeRect(224, 282, 470, 312, dpi),
                     fontBody, theme.muted, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DrawTextLine(hdc, L"中 / 英切换热键", MakeRect(224, 318, 430, 348, dpi),
                     fontBody, theme.muted, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DrawTextLine(hdc, L"繁体", MakeRect(224, 358, 276, 390, dpi),
                     fontBody, theme.muted, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    }

    void DrawAppearancePanel(HDC hdc) {
        DrawSectionHeader(hdc, L"外观与词库", L"主题、字体与候选窗口布局变更会即时反映到预览");
        DrawCandidatePreview(hdc);
        DrawCard(hdc, MakeRect(208, 264, 684, 400, dpi));
        DrawTextLine(hdc, L"皮肤", MakeRect(220, 272, 252, 308, dpi),
                     fontSmall, theme.muted, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DrawTextLine(hdc, L"字体", MakeRect(220, 308, 248, 344, dpi),
                     fontSmall, theme.muted, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DrawTextLine(hdc, L"字号", MakeRect(454, 308, 484, 344, dpi),
                     fontSmall, theme.muted, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    }

    void DrawFuzzyPanel(HDC hdc) {
        DrawSectionHeader(hdc, L"模糊音与翻页", L"按需放宽拼音匹配，并选择候选页切换按键");
        DrawCard(hdc, MakeRect(208, 108, 684, 288, dpi));
        DrawTextLine(hdc, L"模糊音", MakeRect(224, 114, 360, 138, dpi),
                     fontBold, theme.text, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DrawTextLine(hdc, L"快捷操作", MakeRect(410, 114, 500, 138, dpi),
                     fontSmall, theme.muted, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        DrawCard(hdc, MakeRect(208, 296, 684, 424, dpi));
        DrawTextLine(hdc, L"候选翻页", MakeRect(224, 302, 420, 326, dpi),
                     fontBold, theme.text, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    }

    void DrawAboutPanel(HDC hdc) {
        DrawSectionHeader(hdc, L"关于", L"作者、项目主页与开源说明");
        DrawCard(hdc, MakeRect(208, 108, 684, 400, dpi));

        RECT avatarRect = MakeRect(410, 120, 482, 192, dpi);
        Graphics graphics(hdc);
        graphics.SetSmoothingMode(SmoothingModeAntiAlias);
        FillCircle(graphics, avatarRect, RGB(255, 255, 255));
        GraphicsPath clip;
        clip.AddEllipse(avatarRect.left, avatarRect.top,
                        avatarRect.right - avatarRect.left,
                        avatarRect.bottom - avatarRect.top);
        const GraphicsState state = graphics.Save();
        graphics.SetClip(&clip);
        if (avatarImage) {
            graphics.DrawImage(avatarImage.get(), Gdiplus::Rect(
                avatarRect.left, avatarRect.top,
                avatarRect.right - avatarRect.left,
                avatarRect.bottom - avatarRect.top));
        } else {
            DrawTextLine(hdc, L"拼", avatarRect, fontTitle, theme.accent,
                         DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
        graphics.Restore(state);
        Pen avatarBorder(ToColor(theme.accentSoft), static_cast<REAL>(S(2, dpi)));
        graphics.DrawEllipse(&avatarBorder, avatarRect.left, avatarRect.top,
                             avatarRect.right - avatarRect.left,
                             avatarRect.bottom - avatarRect.top);

        DrawTextLine(hdc, L"張小凡", MakeRect(300, 196, 592, 218, dpi),
                     fontTitle, theme.text, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        DrawTextLine(hdc, L"作者 / 开源维护者", MakeRect(300, 218, 592, 236, dpi),
                     fontSmall, theme.muted, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

        Graphics separator(hdc);
        Pen separatorPen(ToColor(theme.border), static_cast<REAL>(S(1, dpi)));
        separator.DrawLine(&separatorPen, S(224, dpi), S(266, dpi),
                           S(668, dpi), S(266, dpi));

        DrawTextLine(hdc, L"项目主页", MakeRect(224, 276, 292, 300, dpi),
                     fontSmall, theme.muted, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        RECT sloganRect = MakeRect(224, 312, 668, 390, dpi);
        FillRoundRect(graphics, sloganRect, S(8, dpi), theme.accentSoft);
        DrawTextLine(hdc,
                     L"一个极简的拼音输入法，开源，不需要联网，隐私完全可控。没有广告，没有后台，没有全家桶，更没有藏在角落里的“推荐安装”。代码干净透明，每一行都看得见。",
                     MakeRect(240, 326, 650, 382, dpi),
                     fontSmall, theme.text, DT_LEFT | DT_WORDBREAK | DT_END_ELLIPSIS);
    }

    void DrawAdvancedPanel(HDC hdc) {
        DrawSectionHeader(hdc, L"教程与性能",
                          L"切换输入法；高速连续输入时暂缓候选计算，停顿后自动恢复");
        DrawCard(hdc, MakeRect(208, 112, 684, 240, dpi));
        DrawTextLine(hdc, L"切换到当前输入法", MakeRect(224, 126, 450, 152, dpi),
                     fontBold, theme.text, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DrawTextLine(hdc, L"1. 打开“设置 → 时间和语言 → 输入 → 高级键盘设置”。",
                     MakeRect(224, 154, 460, 178, dpi), fontSmall, theme.muted,
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        DrawTextLine(hdc, L"2. 将“极简拼音输入法”设为默认，或使用 Win+Space 切换。",
                     MakeRect(224, 178, 460, 202, dpi), fontSmall, theme.muted,
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        DrawCard(hdc, MakeRect(208, 248, 684, 420, dpi));
        DrawTextLine(hdc, L"候选计算性能", MakeRect(224, 256, 312, 284, dpi),
                     fontBold, theme.text, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DrawTextLine(hdc, L"长度", MakeRect(224, 286, 328, 312, dpi),
                     fontSmall, theme.muted, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DrawTextLine(hdc, L"窗口", MakeRect(460, 286, 544, 312, dpi),
                     fontSmall, theme.muted, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DrawTextLine(hdc, L"输入判定", MakeRect(224, 316, 328, 342, dpi),
                     fontSmall, theme.muted, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DrawTextLine(hdc, L"退格判定", MakeRect(460, 316, 544, 342, dpi),
                     fontSmall, theme.muted, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DrawTextLine(hdc, L"输入阈值", MakeRect(224, 346, 328, 372, dpi),
                     fontSmall, theme.muted, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DrawTextLine(hdc, L"退格阈值", MakeRect(460, 346, 544, 372, dpi),
                     fontSmall, theme.muted, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DrawTextLine(hdc, L"输入恢复", MakeRect(224, 376, 328, 402, dpi),
                     fontSmall, theme.muted, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DrawTextLine(hdc, L"退格恢复", MakeRect(460, 376, 544, 402, dpi),
                     fontSmall, theme.muted, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    }

    void DrawStatusBar(HDC hdc) {
        RECT line{S(0, dpi), S(479, dpi), S(720, dpi), S(480, dpi)};
        HBRUSH lineBrush = CreateSolidBrush(theme.border);
        FillRect(hdc, &line, lineBrush);
        DeleteObject(lineBrush);

        Graphics graphics(hdc);
        graphics.SetSmoothingMode(SmoothingModeAntiAlias);
        FillCircle(graphics, MakeRect(18, 495, 26, 503, dpi), statusColor);
        DrawTextLine(hdc, statusText, MakeRect(33, 484, 540, 518, dpi),
                     fontSmall, theme.muted, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        DrawTextLine(hdc, std::wstring(L"极简拼音输入法 ") + PINYINIME_VERSION, MakeRect(472, 484, 570, 518, dpi),
                     fontTiny, RGB(144, 157, 145), DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    }

    void DrawTitleBar(HDC hdc) {
        HBRUSH titleBrush = CreateSolidBrush(theme.title);
        RECT titleBar{0, 0, S(720, dpi), S(44, dpi)};
        FillRect(hdc, &titleBar, titleBrush);
        DeleteObject(titleBrush);

        HBRUSH lineBrush = CreateSolidBrush(theme.border);
        RECT line{0, S(43, dpi), S(720, dpi), S(44, dpi)};
        FillRect(hdc, &line, lineBrush);
        DeleteObject(lineBrush);

        Graphics graphics(hdc);
        graphics.SetSmoothingMode(SmoothingModeAntiAlias);
        if (titleIcon) {
            DrawIconEx(hdc, S(16, dpi), S(9, dpi), titleIcon,
                       S(26, dpi), S(26, dpi), 0, nullptr, DI_NORMAL);
        } else {
            FillRoundRect(graphics, MakeRect(16, 9, 42, 35, dpi), S(7, dpi), theme.accent);
            DrawTextLine(hdc, L"拼", MakeRect(16, 9, 42, 35, dpi), fontBold,
                         RGB(255, 255, 255), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
        DrawTextLine(hdc, L"极简拼音输入法", MakeRect(52, 7, 220, 27, dpi),
                     fontBold, theme.text, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DrawTextLine(hdc, L"设置", MakeRect(52, 24, 220, 39, dpi),
                     fontTiny, theme.muted, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        const bool hovered = PointInRect(closeRect, mousePt);
        if (hovered || closePressed) {
            FillRoundRect(graphics, closeRect, S(6, dpi),
                          closePressed ? RGB(248, 221, 221) : theme.dangerSoft);
        }
        Pen pen(ToColor(hovered ? theme.danger : theme.muted), static_cast<REAL>(S(1, dpi)));
        const int cx = (closeRect.left + closeRect.right) / 2;
        const int cy = (closeRect.top + closeRect.bottom) / 2;
        const int r = S(5, dpi);
        graphics.DrawLine(&pen, cx - r, cy - r, cx + r, cy + r);
        graphics.DrawLine(&pen, cx + r, cy - r, cx - r, cy + r);
    }

    void DrawWindow(HDC hdc) {
        RECT client{0, 0, S(720, dpi), S(520, dpi)};
        HBRUSH background = CreateSolidBrush(theme.window);
        FillRect(hdc, &client, background);
        DeleteObject(background);
        DrawTitleBar(hdc);

        HBRUSH sidebarBrush = CreateSolidBrush(theme.sidebar);
        RECT sidebar{0, S(44, dpi), S(172, dpi), S(480, dpi)};
        FillRect(hdc, &sidebar, sidebarBrush);
        DeleteObject(sidebarBrush);

        HBRUSH sidebarLineBrush = CreateSolidBrush(theme.border);
        RECT sidebarLine{S(171, dpi), S(44, dpi), S(172, dpi), S(480, dpi)};
        FillRect(hdc, &sidebarLine, sidebarLineBrush);
        DeleteObject(sidebarLineBrush);

        RECT content = MakeRect(188, 56, 704, 472, dpi);
        Graphics graphics(hdc);
        graphics.SetSmoothingMode(SmoothingModeAntiAlias);
        FillRoundRect(graphics, content, S(12, dpi), theme.card);
        StrokeRoundRect(graphics, content, S(12, dpi), theme.border, S(1, dpi));

        DrawNav(hdc);
        if (panel == GeneralPanel) DrawGeneralPanel(hdc);
        else if (panel == AppearancePanel) DrawAppearancePanel(hdc);
        else if (panel == FuzzyPanel) DrawFuzzyPanel(hdc);
        else if (panel == AdvancedPanel) DrawAdvancedPanel(hdc);
        else DrawAboutPanel(hdc);

        for (const auto& control : controls) {
            if (control.kind != UiKind::Nav) DrawControl(hdc, control);
        }
        DrawStatusBar(hdc);
        DrawDropdown(hdc);
    }

    int DropdownVisibleRows() const {
        return std::min<int>(9, static_cast<int>(popupItems.size()));
    }

    void ComputePopupLayout() {
        popupItemRects.clear();
        if (!openDropdownId) return;
        const UiControl* control = FindControl(static_cast<UiId>(openDropdownId));
        if (!control) return;
        const int count = static_cast<int>(popupItems.size());
        const int visible = std::min<int>(9, count);
        if (visible <= 0) return;
        const int rowH = S(32, dpi);
        const int height = visible * rowH + S(8, dpi);
        const int width = std::max<int>(static_cast<int>(control->rect.right - control->rect.left), S(150, dpi));
        int left = control->rect.left;
        int top = control->rect.bottom + S(4, dpi);
        if (top + height > S(472, dpi)) top = control->rect.top - height - S(4, dpi);
        left = std::clamp(left, S(8, dpi), S(712, dpi) - width);
        top = std::clamp(top, S(50, dpi), S(472, dpi) - height);
        popupRect = RECT{left, top, left + width, top + height};
        for (int i = 0; i < visible; ++i) {
            popupItemRects.push_back(RECT{
                popupRect.left + S(4, dpi),
                popupRect.top + S(4, dpi) + i * rowH,
                popupRect.right - S(4, dpi),
                popupRect.top + S(4, dpi) + (i + 1) * rowH
            });
        }
    }

    void DrawDropdown(HDC hdc) {
        if (!openDropdownId || popupItems.empty()) return;
        ComputePopupLayout();
        Graphics graphics(hdc);
        graphics.SetSmoothingMode(SmoothingModeAntiAlias);
        RECT shadow = popupRect;
        OffsetRect(&shadow, 0, S(2, dpi));
        InflateRect(&shadow, S(1, dpi), S(1, dpi));
        FillRoundRect(graphics, shadow, S(8, dpi), RGB(38, 52, 40), 24);
        FillRoundRect(graphics, popupRect, S(8, dpi), RGB(255, 255, 255));
        StrokeRoundRect(graphics, popupRect, S(8, dpi), theme.borderStrong, S(1, dpi));

        for (size_t i = 0; i < popupItemRects.size(); ++i) {
            const int itemIndex = dropdownOffset + static_cast<int>(i);
            if (itemIndex >= static_cast<int>(popupItems.size())) break;
            const bool selected = itemIndex == ComboSelectedIndex(static_cast<UiId>(openDropdownId));
            const bool cursor = itemIndex == dropdownCursor;
            const bool hovered = PointInRect(popupItemRects[i], mousePt);
            RECT row = popupItemRects[i];
            InflateRect(&row, -S(1, dpi), -S(1, dpi));
            if (cursor || hovered) {
                FillRoundRect(graphics, row, S(5, dpi), selected ? theme.accentSoft : RGB(245, 249, 245));
            }
            RECT textRect = row;
            textRect.left += S(9, dpi);
            textRect.right -= S(9, dpi);
            DrawTextLine(hdc, popupItems[static_cast<size_t>(itemIndex)], textRect,
                         selected ? fontBold : fontBody, selected ? theme.accent : theme.text,
                         DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            if (selected) {
                RECT dot = RECT{row.left + S(2, dpi), (row.top + row.bottom) / 2 - S(2, dpi),
                                row.left + S(6, dpi), (row.top + row.bottom) / 2 + S(2, dpi)};
                FillCircle(graphics, dot, theme.accent);
            }
        }

        if (static_cast<int>(popupItems.size()) > DropdownVisibleRows()) {
            const int trackHeight = popupRect.bottom - popupRect.top - S(12, dpi);
            const int visible = DropdownVisibleRows();
            const int thumbHeight = std::max(S(18, dpi), trackHeight * visible /
                                                       static_cast<int>(popupItems.size()));
            const int maxOffset = static_cast<int>(popupItems.size()) - visible;
            const int thumbTop = popupRect.top + S(6, dpi) +
                (trackHeight - thumbHeight) * (maxOffset > 0 ? dropdownOffset / maxOffset : 0);
            RECT rail{popupRect.right - S(5, dpi), popupRect.top + S(6, dpi),
                      popupRect.right - S(3, dpi), popupRect.bottom - S(6, dpi)};
            RECT thumb{rail.left, thumbTop, rail.right, thumbTop + thumbHeight};
            FillRoundRect(graphics, rail, S(1, dpi), RGB(231, 235, 230));
            FillRoundRect(graphics, thumb, S(1, dpi), theme.borderStrong);
        }
    }

    UiControl* HitTestControl(POINT pt) {
        for (auto it = controls.rbegin(); it != controls.rend(); ++it) {
            if (PointInRect(it->rect, pt)) return &*it;
        }
        return nullptr;
    }

    int HitTestDropdownItem(POINT pt) const {
        if (!openDropdownId) return -1;
        for (size_t i = 0; i < popupItemRects.size(); ++i) {
            if (PointInRect(popupItemRects[i], pt)) return dropdownOffset + static_cast<int>(i);
        }
        return -1;
    }

    void EnsureDropdownCursorVisible() {
        const int visible = DropdownVisibleRows();
        if (visible <= 0) return;
        if (dropdownCursor < dropdownOffset) dropdownOffset = dropdownCursor;
        if (dropdownCursor >= dropdownOffset + visible) dropdownOffset = dropdownCursor - visible + 1;
        dropdownOffset = std::clamp(dropdownOffset, 0,
                                    std::max(0, static_cast<int>(popupItems.size()) - visible));
    }

    void OpenDropdown(UiId id) {
        const UiControl* control = FindControl(id);
        if (!control || control->disabled) return;
        popupItems = ComboItems(id);
        if (popupItems.empty()) return;
        openDropdownId = static_cast<int>(id);
        dropdownCursor = std::clamp(ComboSelectedIndex(id), 0, static_cast<int>(popupItems.size()) - 1);
        const int visible = DropdownVisibleRows();
        dropdownOffset = std::clamp(dropdownCursor - visible + 1, 0,
                                    std::max(0, static_cast<int>(popupItems.size()) - visible));
        ComputePopupLayout();
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    void CloseDropdown() {
        if (!openDropdownId) return;
        openDropdownId = 0;
        dropdownOffset = 0;
        dropdownCursor = 0;
        pressedDropdownIndex = -1;
        popupItems.clear();
        popupItemRects.clear();
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    void PersistNow() {
        bool saved = false;
        if (callbacks.persistSettings) saved = callbacks.persistSettings(settings);
        if (saved) {
            dirty = false;
            statusText = L"设置已自动保存";
            statusColor = theme.success;
            if (callbacks.settingsChanged) callbacks.settingsChanged(settings);
        } else {
            dirty = true;
            statusText = L"设置保存失败，请检查程序目录写入权限";
            statusColor = theme.danger;
        }
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    void OnSettingChanged() {
        selectedSkin = FindMatchingSkin();
        InvalidateRect(hwnd, nullptr, FALSE);
        PersistNow();
    }

    void ApplyComboIndex(UiId id, int index) {
        if (index < 0) return;
        switch (id) {
        case DoubleSchemeControl:
            if (index < static_cast<int>(kDoublePinyinSchemeCount)) {
                settings.doublePinyinScheme = static_cast<DoublePinyinScheme>(index);
            }
            break;
        case CandidateCountControl:
            if (index >= 0 && index <= 6) settings.candidateCount = index + 3;
            break;
        case ToggleHotkeyControl:
            ApplyHotkeyIndex(index, settings.toggleHotkey, settings.toggleModifier);
            break;
        case ConversionControl:
            if (index >= 0 && index <= static_cast<int>(ChineseConversion::TaiwanPhrases)) {
                settings.conversion = static_cast<ChineseConversion>(index);
            }
            break;
        case SkinControl:
            if (index >= 0 && index < PinyinSettings::SKIN_COUNT) {
                selectedSkin = index;
                settings.applySkin(index);
            }
            break;
        case FontNameControl:
            if (index >= 0 && index < static_cast<int>(fonts.size())) settings.fontName = fonts[index];
            break;
        case FontSizeControl:
            if (index >= 0 && index <= 24) settings.fontSize = index + 12;
            break;
        case HighSpeedLengthControl:
            settings.highSpeedLengthThreshold = std::clamp(index, 0, 28) + 4;
            break;
        case HighSpeedWindowControl:
            settings.highSpeedWindowSize = std::clamp(index, 0, 10) + 2;
            settings.highSpeedInputDecisionCount =
                std::min(settings.highSpeedInputDecisionCount, settings.highSpeedWindowSize);
            settings.highSpeedBackspaceDecisionCount =
                std::min(settings.highSpeedBackspaceDecisionCount, settings.highSpeedWindowSize);
            break;
        case HighSpeedInputDecisionControl:
            settings.highSpeedInputDecisionCount = index + 1;
            break;
        case HighSpeedBackspaceDecisionControl:
            settings.highSpeedBackspaceDecisionCount = index + 1;
            break;
        case HighSpeedFrequencyControl:
            settings.highSpeedFrequencyThresholdMs = index * 5 + 20;
            break;
        case HighSpeedBackspaceFrequencyControl:
            settings.highSpeedBackspaceFrequencyThresholdMs = index * 5 + 20;
            break;
        case HighSpeedInputResumeControl:
            settings.highSpeedInputResumeDelayMs = index * 10 + 40;
            break;
        case HighSpeedBackspaceResumeControl:
            settings.highSpeedBackspaceResumeDelayMs = index * 10 + 60;
            break;
        default:
            return;
        }
        OnSettingChanged();
    }

    void ApplySegmentIndex(UiId id, int index) {
        if (id != InputModeControl) return;
        settings.inputMode = index == 1 ? InputMode::DoublePinyin : InputMode::FullPinyin;
        if (UiControl* scheme = FindControl(DoubleSchemeControl)) {
            scheme->disabled = settings.inputMode != InputMode::DoublePinyin;
        }
        OnSettingChanged();
    }

    void AdjustControl(UiId id, int delta) {
        UiControl* control = FindControl(id);
        if (!control || control->disabled) return;
        if (id == InputModeControl) {
            int current = settings.inputMode == InputMode::DoublePinyin ? 1 : 0;
            ApplySegmentIndex(id, std::clamp(current + (delta > 0 ? 1 : -1), 0, 1));
            return;
        }
        if (id == SkinControl || id == DoubleSchemeControl || id == CandidateCountControl ||
            id == ToggleHotkeyControl || id == FontNameControl || id == FontSizeControl ||
            id == HighSpeedLengthControl || id == HighSpeedWindowControl ||
            id == HighSpeedInputDecisionControl || id == HighSpeedBackspaceDecisionControl ||
            id == HighSpeedFrequencyControl || id == HighSpeedBackspaceFrequencyControl ||
            id == HighSpeedInputResumeControl || id == HighSpeedBackspaceResumeControl) {
            int count = static_cast<int>(ComboItems(id).size());
            if (count <= 0) return;
            int next = ComboSelectedIndex(id) + (delta > 0 ? 1 : -1);
            if (next < 0) next = count - 1;
            if (next >= count) next = 0;
            ApplyComboIndex(id, next);
            // Decision counts are bounded by the window size; rebuild so both
            // dropdowns reflect the updated choices immediately.
            if (id == HighSpeedWindowControl) BuildLayout();
            return;
        }
        if (control->kind == UiKind::Switch) {
            if (delta > 0 && !IsSwitchOn(id)) {
                SetSwitch(id, true);
                OnSettingChanged();
            } else if (delta < 0 && IsSwitchOn(id)) {
                SetSwitch(id, false);
                OnSettingChanged();
            }
        }
    }

    void ChooseAccentColor() {
        static COLORREF customColors[16]{};
        CHOOSECOLORW dialog{};
        dialog.lStructSize = sizeof(dialog);
        dialog.hwndOwner = hwnd;
        dialog.rgbResult = settings.inputColor;
        dialog.lpCustColors = customColors;
        dialog.Flags = CC_FULLOPEN | CC_RGBINIT;
        if (!ChooseColorW(&dialog)) return;
        const COLORREF base = dialog.rgbResult;
        const bool lightTheme = Luminance(settings.bgColor) > 128;
        if (lightTheme) {
            settings.bgColor = MixColor(base, RGB(255, 255, 255), 89);
            settings.borderColor = MixColor(base, RGB(255, 255, 255), 56);
            settings.textColor = MixColor(base, RGB(20, 30, 22), 78);
            settings.indexColor = MixColor(base, RGB(24, 42, 28), 35);
            settings.inputColor = MixColor(base, RGB(15, 30, 20), 45);
        } else {
            settings.bgColor = MixColor(base, RGB(12, 14, 12), 80);
            settings.borderColor = MixColor(base, RGB(5, 8, 5), 55);
            settings.textColor = MixColor(base, RGB(245, 248, 244), 78);
            settings.indexColor = MixColor(base, RGB(245, 248, 244), 58);
            settings.inputColor = MixColor(base, RGB(250, 252, 250), 38);
        }
        selectedSkin = -1;
        OnSettingChanged();
    }

    void ActivateControl(UiId id) {
        switch (id) {
        case NavGeneral:
        case NavAppearance:
        case NavFuzzy:
        case NavAdvanced:
        case NavAbout:
            panel = id == NavGeneral ? GeneralPanel :
                    id == NavAppearance ? AppearancePanel :
                    id == NavFuzzy ? FuzzyPanel :
                    id == NavAdvanced ? AdvancedPanel : AboutPanel;
            focusId = id;
            CloseDropdown();
            BuildLayout();
            InvalidateRect(hwnd, nullptr, FALSE);
            return;
        case InputModeControl:
            ApplySegmentIndex(id, settings.inputMode == InputMode::DoublePinyin ? 0 : 1);
            return;
        case DoubleSchemeControl:
        case ConversionControl:
        case CandidateCountControl:
        case ToggleHotkeyControl:
        case SkinControl:
        case FontNameControl:
        case FontSizeControl:
        case HighSpeedLengthControl:
        case HighSpeedWindowControl:
        case HighSpeedInputDecisionControl:
        case HighSpeedBackspaceDecisionControl:
        case HighSpeedFrequencyControl:
        case HighSpeedBackspaceFrequencyControl:
        case HighSpeedInputResumeControl:
        case HighSpeedBackspaceResumeControl:
            OpenDropdown(id);
            return;
        case CustomColorControl:
            ChooseAccentColor();
            return;
        case VerticalLayoutControl:
        case ChinesePunctuationControl:
        case MixedChineseEnglishControl:
        case ShowGearControl:
        case RoundedCornerControl:
        case FuzzyZControl:
        case FuzzyCControl:
        case FuzzySControl:
        case FuzzyNControl:
        case FuzzyFControl:
        case FuzzyRControl:
        case FuzzyAnAngControl:
        case FuzzyEnControl:
        case FuzzyInControl:
        case FuzzyHuangWangControl:
        case PageUpDownControl:
        case PageMinusEqualsControl:
        case PageCommaPeriodControl:
        case PageTabControl:
        case PageBracketControl:
        case HighSpeedEnabledControl:
            SetSwitch(id, !IsSwitchOn(id));
            if (id == HighSpeedEnabledControl) BuildLayout();
            OnSettingChanged();
            return;
        case FuzzySelectAllControl:
            settings.fuzzyZ_Zh = settings.fuzzyC_Ch = settings.fuzzyS_Sh = true;
            settings.fuzzyN_L = settings.fuzzyR_L = settings.fuzzyF_H = true;
            settings.fuzzyAn_Ang = settings.fuzzyEn_Eng = settings.fuzzyIn_Ing = true;
            settings.fuzzyHuang_Wang = true;
            OnSettingChanged();
            return;
        case FuzzyClearAllControl:
            settings.fuzzyZ_Zh = settings.fuzzyC_Ch = settings.fuzzyS_Sh = false;
            settings.fuzzyN_L = settings.fuzzyR_L = settings.fuzzyF_H = false;
            settings.fuzzyAn_Ang = settings.fuzzyEn_Eng = settings.fuzzyIn_Ing = false;
            settings.fuzzyHuang_Wang = false;
            OnSettingChanged();
            return;
        case ManageDictionaryControl:
            if (callbacks.openUserDictionary) callbacks.openUserDictionary(hwnd);
            return;
        case AboutAuthorControl:
            ShellExecuteW(hwnd, L"open", L"https://github.com/whyb", nullptr, nullptr, SW_SHOWNORMAL);
            return;
        case AboutProjectControl:
            ShellExecuteW(hwnd, L"open", L"https://github.com/whyb/PinYinIME", nullptr, nullptr, SW_SHOWNORMAL);
            return;
        case OpenKeyboardSettingsControl:
            ShellExecuteW(hwnd, L"open", L"ms-settings:keyboard-advanced",
                          nullptr, nullptr, SW_SHOWNORMAL);
            statusText = L"已打开高级键盘设置";
            statusColor = theme.accent;
            InvalidateRect(hwnd, nullptr, FALSE);
            return;
        case UninstallApplicationControl: {
            if (MessageBoxW(hwnd, L"确认要卸载极简拼音输入法吗？\n\n将启动独立卸载程序继续操作。",
                    L"确认卸载", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) {
                return;
            }
            const std::wstring installDir = pinyin_paths::ModuleDirectoryW();
            const std::wstring uninstaller = pinyin_paths::JoinPath(installDir, L"uninstaller.exe");
            if (GetFileAttributesW(uninstaller.c_str()) == INVALID_FILE_ATTRIBUTES) {
                MessageBoxW(hwnd, L"找不到 uninstaller.exe，请重新安装后再卸载。",
                            L"无法卸载", MB_OK | MB_ICONERROR);
                return;
            }
            PersistNow();
            SHELLEXECUTEINFOW execute = { sizeof(execute) };
            execute.fMask = SEE_MASK_NOCLOSEPROCESS;
            execute.lpVerb = L"open";
            execute.lpFile = uninstaller.c_str();
            execute.lpDirectory = installDir.c_str();
            execute.nShow = SW_SHOWNORMAL;
            if (!ShellExecuteExW(&execute)) {
                MessageBoxW(hwnd, L"无法启动卸载程序。", L"卸载失败", MB_OK | MB_ICONERROR);
                return;
            }
            if (execute.hProcess) CloseHandle(execute.hProcess);
            HWND owner = parent;
            DestroyWindow(hwnd);
            if (owner) PostMessageW(owner, WM_CLOSE, 0, 0);
            else PostQuitMessage(0);
            return;
        }
        case RestoreDefaultsControl:
            if (MessageBoxW(hwnd, L"将所有设置恢复为默认值？", L"恢复默认",
                            MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES) {
                settings.resetToDefaults();
                selectedSkin = PinyinSettings::SKIN_COUNT - 1;
                focusId = NavGeneral + panel;
                BuildLayout();
                InvalidateRect(hwnd, nullptr, FALSE);
                PersistNow();
                statusText = L"已恢复默认设置";
                statusColor = theme.success;
            }
            return;
        default:
            return;
        }
    }

    std::vector<UiId> FocusOrder() const {
        std::vector<UiId> order;
        order.push_back(NavGeneral);
        order.push_back(NavAppearance);
        order.push_back(NavFuzzy);
        order.push_back(NavAdvanced);
        order.push_back(NavAbout);
        for (const auto& control : controls) {
            if (control.kind != UiKind::Nav && control.id != RestoreDefaultsControl &&
                !control.disabled) {
                order.push_back(control.id);
            }
        }
        order.push_back(RestoreDefaultsControl);
        return order;
    }

    void CycleFocus(int direction) {
        auto order = FocusOrder();
        if (order.empty()) return;
        auto it = std::find(order.begin(), order.end(), static_cast<UiId>(focusId));
        int index = it == order.end() ? 0 : static_cast<int>(it - order.begin());
        index = (index + direction + static_cast<int>(order.size())) %
                static_cast<int>(order.size());
        focusId = static_cast<int>(order[static_cast<size_t>(index)]);
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    void ApplyDropdownCursor() {
        if (!openDropdownId || dropdownCursor < 0 ||
            dropdownCursor >= static_cast<int>(popupItems.size())) return;
        const UiId id = static_cast<UiId>(openDropdownId);
        const int chosen = dropdownCursor;
        CloseDropdown();
        ApplyComboIndex(id, chosen);
        focusId = id;
    }

    void HandleKeyDown(WPARAM key) {
        if (openDropdownId) {
            const int count = static_cast<int>(popupItems.size());
            if (key == VK_ESCAPE) {
                CloseDropdown();
                return;
            }
            if (key == VK_UP || key == VK_DOWN) {
                dropdownCursor = std::clamp(dropdownCursor + (key == VK_UP ? -1 : 1), 0, count - 1);
                EnsureDropdownCursorVisible();
                InvalidateRect(hwnd, nullptr, FALSE);
                return;
            }
            if (key == VK_HOME) {
                dropdownCursor = 0;
                EnsureDropdownCursorVisible();
                InvalidateRect(hwnd, nullptr, FALSE);
                return;
            }
            if (key == VK_END) {
                dropdownCursor = count - 1;
                EnsureDropdownCursorVisible();
                InvalidateRect(hwnd, nullptr, FALSE);
                return;
            }
            if (key == VK_RETURN || key == VK_SPACE) {
                ApplyDropdownCursor();
                return;
            }
            if (key == VK_TAB) {
                CloseDropdown();
            }
        }

        if (key == VK_TAB) {
            CycleFocus((GetKeyState(VK_SHIFT) & 0x8000) ? -1 : 1);
            return;
        }
        if (key == VK_ESCAPE) {
            DestroyWindow(hwnd);
            return;
        }
        if (key == VK_LEFT || key == VK_RIGHT) {
            AdjustControl(static_cast<UiId>(focusId), key == VK_RIGHT ? 1 : -1);
            return;
        }
        if (key == VK_UP || key == VK_DOWN) {
            if (focusId >= NavGeneral && focusId <= NavAbout) {
                CycleFocus(key == VK_UP ? -1 : 1);
            } else {
                AdjustControl(static_cast<UiId>(focusId), key == VK_DOWN ? 1 : -1);
            }
            return;
        }
        if (key == VK_RETURN || key == VK_SPACE) {
            ActivateControl(static_cast<UiId>(focusId));
            return;
        }
    }

    void HandleMouseMove(POINT pt) {
        mousePt = pt;
        if (!trackingMouse) {
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&track);
            trackingMouse = true;
        }
        UiControl* control = HitTestControl(pt);
        int nextHover = control ? static_cast<int>(control->id) : 0;
        if (openDropdownId && PointInRect(popupRect, pt)) nextHover = openDropdownId;
        const bool nextCloseHover = PointInRect(closeRect, pt);
        const bool redraw = nextHover != hoverId || nextCloseHover != closeHover || openDropdownId;
        hoverId = nextHover;
        closeHover = nextCloseHover;
        if (redraw) InvalidateRect(hwnd, nullptr, FALSE);
    }

    void HandleMouseDown(POINT pt) {
        mousePt = pt;
        SetFocus(hwnd);
        if (openDropdownId) {
            const int item = HitTestDropdownItem(pt);
            if (item >= 0) {
                pressedDropdownIndex = item;
                SetCapture(hwnd);
                InvalidateRect(hwnd, nullptr, FALSE);
                return;
            }
            if (!PointInRect(popupRect, pt)) CloseDropdown();
        }
        if (PointInRect(closeRect, pt)) {
            closePressed = true;
            SetCapture(hwnd);
            InvalidateRect(hwnd, nullptr, FALSE);
            return;
        }
        UiControl* control = HitTestControl(pt);
        if (!control) {
            SetFocus(hwnd);
            return;
        }
        focusId = static_cast<int>(control->id);
        pressedId = static_cast<int>(control->id);
        SetCapture(hwnd);
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    void HandleMouseUp(POINT pt) {
        mousePt = pt;
        if (pressedDropdownIndex >= 0) {
            const int index = pressedDropdownIndex;
            pressedDropdownIndex = -1;
            ReleaseCapture();
            if (HitTestDropdownItem(pt) == index && index < static_cast<int>(popupItems.size())) {
                const UiId id = static_cast<UiId>(openDropdownId);
                CloseDropdown();
                ApplyComboIndex(id, index);
                focusId = id;
            }
            InvalidateRect(hwnd, nullptr, FALSE);
            return;
        }
        if (closePressed) {
            closePressed = false;
            ReleaseCapture();
            if (PointInRect(closeRect, pt)) DestroyWindow(hwnd);
            return;
        }
        if (pressedId) {
            const int id = pressedId;
            pressedId = 0;
            ReleaseCapture();
            UiControl* control = HitTestControl(pt);
            if (control && static_cast<int>(control->id) == id) {
                ActivateControl(static_cast<UiId>(id));
            }
            InvalidateRect(hwnd, nullptr, FALSE);
        }
    }

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
        Impl* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (message == WM_NCCREATE) {
            auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
            self = static_cast<Impl*>(create->lpCreateParams);
            self->hwnd = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        if (!self) return DefWindowProcW(hwnd, message, wParam, lParam);

        switch (message) {
        case WM_CREATE: {
            self->dpi = DpiHelper::GetDpiForWindowCompat(hwnd);
            self->RecreateResources();
            HICON windowIcon = LoadIconW(self->instance, MAKEINTRESOURCEW(IDI_APP_ICON));
            SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(windowIcon));
            SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(windowIcon));
            self->BuildLayout();
            return 0;
        }

        case WM_ERASEBKGND:
            return TRUE;

        case WM_PAINT: {
            PAINTSTRUCT paint{};
            HDC hdc = BeginPaint(hwnd, &paint);
            RECT client{};
            GetClientRect(hwnd, &client);
            self->EnsureBackBuffer(hdc, client.right, client.bottom);
            if (self->memDc && self->memBitmap) {
                self->DrawWindow(self->memDc);
                BitBlt(hdc, 0, 0, client.right, client.bottom,
                       self->memDc, 0, 0, SRCCOPY);
            } else {
                self->DrawWindow(hdc);
            }
            EndPaint(hwnd, &paint);
            return 0;
        }

        case WM_SIZE:
            self->BuildLayout();
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;

        case WM_DPICHANGED: {
            const UINT newDpi = HIWORD(wParam);
            if (newDpi && newDpi != self->dpi) {
                const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
                SetWindowPos(hwnd, nullptr, suggested->left, suggested->top,
                             suggested->right - suggested->left,
                             suggested->bottom - suggested->top,
                             SWP_NOZORDER | SWP_NOACTIVATE);
                self->dpi = newDpi;
                self->RecreateResources();
                self->BuildLayout();
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }

        case WM_NCHITTEST: {
            POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            ScreenToClient(hwnd, &pt);
            if (PointInRect(self->closeRect, pt)) return HTCLIENT;
            if (pt.y >= 0 && pt.y < S(44, self->dpi)) return HTCAPTION;
            return HTCLIENT;
        }

        case WM_SETCURSOR: {
            if (LOWORD(lParam) == HTCLIENT) {
                POINT pt{};
                GetCursorPos(&pt);
                ScreenToClient(hwnd, &pt);
                if (PointInRect(self->closeRect, pt) || self->HitTestControl(pt) ||
                    self->HitTestDropdownItem(pt) >= 0) {
                    SetCursor(LoadCursorW(nullptr, IDC_HAND));
                    return TRUE;
                }
            }
            break;
        }

        case WM_MOUSEMOVE:
            self->HandleMouseMove(POINT{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
            return 0;

        case WM_MOUSELEAVE:
            self->trackingMouse = false;
            self->hoverId = 0;
            self->closeHover = false;
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;

        case WM_LBUTTONDOWN:
            self->HandleMouseDown(POINT{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
            return 0;

        case WM_LBUTTONUP:
            self->HandleMouseUp(POINT{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
            return 0;

        case WM_MOUSEWHEEL: {
            if (self->openDropdownId) {
                const int delta = GET_WHEEL_DELTA_WPARAM(wParam) > 0 ? -1 : 1;
                int visible = self->DropdownVisibleRows();
                int maxOffset = std::max(0, static_cast<int>(self->popupItems.size()) - visible);
                self->dropdownOffset = std::clamp(self->dropdownOffset + delta * 2, 0, maxOffset);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }

        case WM_KEYDOWN:
            self->HandleKeyDown(wParam);
            return 0;

        case WM_GETDLGCODE:
            return DLGC_WANTALLKEYS | DLGC_WANTARROWS | DLGC_WANTTAB;

        case WM_SETFOCUS:
        case WM_KILLFOCUS:
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;

        case WM_COMMAND:
            if (lParam == 0 || HIWORD(wParam) == BN_CLICKED) {
                self->ActivateControl(static_cast<UiId>(LOWORD(wParam)));
            }
            return 0;

        case WM_NOTIFY: {
            auto* header = reinterpret_cast<NMHDR*>(lParam);
            if (header && header->code == NM_CUSTOMDRAW) {
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }

        case SettingsWindow::kRefreshPreviewMessage:
            self->settings = g_settings;
            self->selectedSkin = self->FindMatchingSkin();
            self->BuildLayout();
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;

        case WM_THEMECHANGED:
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;

        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;

        case WM_DESTROY:
            if (GetCapture() == hwnd) ReleaseCapture();
            self->ReleaseResources();
            return 0;

        case WM_NCDESTROY:
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            return DefWindowProcW(hwnd, message, wParam, lParam);

        default:
            break;
        }
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }
};

bool SettingsWindow::activateExisting() {
    HWND existing = FindWindowW(kSettingsClass, kSettingsTitle);
    if (!existing) return false;
    if (IsIconic(existing)) ShowWindow(existing, SW_RESTORE);
    else ShowWindow(existing, SW_SHOW);
    BringWindowToTop(existing);
    SetForegroundWindow(existing);
    return true;
}

void SettingsWindow::show(HINSTANCE instance, HWND parent, SettingsWindowCallbacks callbacks) {
    if (activateExisting()) return;
    if (!callbacks.persistSettings) callbacks.persistSettings = DefaultPersistSettings;
    if (!callbacks.settingsChanged) callbacks.settingsChanged = DefaultNotifySettingsChanged;
    if (!callbacks.openUserDictionary) callbacks.openUserDictionary = DefaultOpenUserDictionary;

    auto* self = new Impl(instance, parent, std::move(callbacks));
    WNDCLASSEXW windowClass{};
    windowClass.cbSize = sizeof(windowClass);
    windowClass.style = CS_DBLCLKS;
    windowClass.lpfnWndProc = Impl::WndProc;
    windowClass.hInstance = instance;
    windowClass.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(IDI_APP_ICON));
    windowClass.hIconSm = windowClass.hIcon;
    windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    windowClass.hbrBackground = nullptr;
    windowClass.lpszClassName = kSettingsClass;
    RegisterClassExW(&windowClass);

    POINT anchor{};
    GetCursorPos(&anchor);
    UINT dpi = DpiHelper::GetDpiForPoint(anchor);
    if (parent) dpi = DpiHelper::GetDpiForWindowCompat(parent);
    self->dpi = dpi;

    const int width = S(720, dpi);
    const int height = S(520, dpi);
    HWND hwnd = CreateWindowExW(WS_EX_APPWINDOW,
        kSettingsClass, kSettingsTitle, WS_POPUP | WS_CLIPCHILDREN,
        CW_USEDEFAULT, CW_USEDEFAULT, width, height,
        parent, nullptr, instance, self);
    if (!hwnd) {
        delete self;
        return;
    }

    HMONITOR monitor = MonitorFromWindow(parent ? parent : hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO monitorInfo{sizeof(monitorInfo)};
    if (GetMonitorInfoW(monitor, &monitorInfo)) {
        const RECT& work = monitorInfo.rcWork;
        const int x = work.left + ((work.right - work.left) - width) / 2;
        const int y = work.top + ((work.bottom - work.top) - height) / 2;
        SetWindowPos(hwnd, nullptr, x, y, width, height, SWP_SHOWWINDOW | SWP_NOACTIVATE);
    } else {
        ShowWindow(hwnd, SW_SHOWNORMAL);
    }

    SetForegroundWindow(hwnd);
    SetFocus(hwnd);
    UpdateWindow(hwnd);

    MSG message{};
    while (IsWindow(hwnd) && GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    delete self;
}
