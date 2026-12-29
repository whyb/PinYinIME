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
#include "../shared/emoji_text_renderer.h"
#include "../shared/ime_ipc.h"
#include "../shared/theme_utils.h"
#include "../shared/utf_utils.h"
#include "../shared/runtime_paths.h"
#include "../shared/professional_dictionaries.h"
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

constexpr int kBaseWindowWidth = 720;
constexpr int kBaseWindowHeight = 520;
constexpr int kContentViewportLeft = 188;
constexpr int kContentViewportTop = 108;
constexpr int kContentViewportRight = 704;
constexpr int kContentViewportBottom = 472;
constexpr int kProfessionalCardTop = 468;
constexpr int kProfessionalRowsStart = 524;
constexpr int kProfessionalRowHeight = 29;
constexpr int kProfessionalControlHeight = 27;
constexpr int kProfessionalColumns = 2;

enum UiId : int {
    NavGeneral = 100,
    NavAppearance,
    NavFuzzy,
    NavShortcuts,
    NavAbout,

    InputModeControl = 200,
    DoubleSchemeControl,
    CandidateCountControl,
    CandidateCompactnessControl,
    ChineseEnglishCtrlSpaceControl,
    ChineseEnglishShiftControl,
    ChineseEnglishCtrlControl,
    FullWidthHotkeyControl,
    TraditionalHotkeyControl,
    TraditionalLetterControl,
    ConversionControl,
    MixedChineseEnglishControl,
    AutoPinyinCorrectionControl,
    VerticalLayoutControl,
    ChinesePunctuationControl,
    SmartCandidateEmojiControl,
    SmartCandidateOthersControl,
    EnableVModeControl,

    SkinControl = 300,
    CustomColorControl,
    FontNameControl,
    FontSizeControl,
    ShowGearControl,
    RoundedCornerControl,
    FollowSystemThemeControl,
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

    AboutAuthorControl = 600,
    AboutProjectControl,
    RestoreDefaultsControl,

    ProfessionalDictionaryControlBase = 800
};

enum class UiKind {
    Nav,
    Segment,
    Combo,
    Switch,
    Button,
    ColorButton,
    Link,
    CheckBox
};

struct UiControl {
    UiId id = RestoreDefaultsControl;
    UiKind kind = UiKind::Button;
    RECT rect{};
    int panel = -1;
    bool disabled = false;
};

using ThemePalette = pinyin_theme::UiPalette;
using pinyin_ui::Luminance;
using pinyin_ui::MixColor;
using pinyin_ui::ToColor;

int S(int px, UINT dpi) {
    return pinyin_ui::ScalePx(px, dpi);
}

RECT MakeRect(int left, int top, int right, int bottom, UINT dpi) {
    return RECT{S(left, dpi), S(top, dpi), S(right, dpi), S(bottom, dpi)};
}

bool PointInRect(const RECT& rect, POINT pt) {
    return pt.x >= rect.left && pt.x < rect.right && pt.y >= rect.top && pt.y < rect.bottom;
}

int ProfessionalDictionaryIndexFromId(int id) {
    const int index = id - static_cast<int>(ProfessionalDictionaryControlBase);
    return index >= 0 && index < static_cast<int>(kProfessionalDictionaryCount)
        ? index : -1;
}

int ProfessionalDictionaryRows() {
    return static_cast<int>((kProfessionalDictionaryCount + kProfessionalColumns - 1) /
                            kProfessionalColumns);
}

int ProfessionalCardBottomLogical() {
    return kProfessionalRowsStart + ProfessionalDictionaryRows() * kProfessionalRowHeight + 10;
}

int FuzzyContentHeightLogical() {
    return ProfessionalCardBottomLogical() + 14;
}

struct WindowMetrics {
    UINT actualDpi = 96;
    UINT uiDpi = 96;
    int width = kBaseWindowWidth;
    int height = kBaseWindowHeight;
    int x = 0;
    int y = 0;
};

WindowMetrics ComputeWindowMetrics(const RECT& work, UINT actualDpi, bool centerOnWorkArea) {
    WindowMetrics metrics;
    metrics.actualDpi = actualDpi ? actualDpi : 96;
    const int margin = 8;
    const int workWidth = (std::max)(1, static_cast<int>(work.right - work.left) - margin * 2);
    const int workHeight = (std::max)(1, static_cast<int>(work.bottom - work.top) - margin * 2);
    const UINT fitWidthDpi = static_cast<UINT>(
        (std::max)(1, workWidth) * 96 / kBaseWindowWidth);
    const UINT fitHeightDpi = static_cast<UINT>(
        (std::max)(1, workHeight) * 96 / kBaseWindowHeight);
    const UINT fitDpi = (std::min)(fitWidthDpi, fitHeightDpi);
    metrics.uiDpi = (std::max)(24u, (std::min)(metrics.actualDpi, fitDpi));
    metrics.width = (std::max)(1, static_cast<int>(
        static_cast<long long>(kBaseWindowWidth) * metrics.uiDpi / 96));
    metrics.height = (std::max)(1, static_cast<int>(
        static_cast<long long>(kBaseWindowHeight) * metrics.uiDpi / 96));
    metrics.width = (std::min)(metrics.width, (std::max)(1, static_cast<int>(work.right - work.left)));
    metrics.height = (std::min)(metrics.height, (std::max)(1, static_cast<int>(work.bottom - work.top)));
    if (centerOnWorkArea) {
        metrics.x = work.left + (static_cast<int>(work.right - work.left) - metrics.width) / 2;
        metrics.y = work.top + (static_cast<int>(work.bottom - work.top) - metrics.height) / 2;
    } else {
        metrics.x = static_cast<int>(work.left);
        metrics.y = static_cast<int>(work.top);
    }
    return metrics;
}

void AddRoundRect(GraphicsPath& path, const RECT& rect, int radius) {
    pinyin_ui::AddRoundedRect(path, rect, radius);
}

void FillRoundRect(Graphics& graphics, const RECT& rect, int radius, COLORREF color,
                   BYTE alpha = 255) {
    pinyin_ui::FillRoundedRect(graphics, rect, radius, color, alpha);
}

void StrokeRoundRect(Graphics& graphics, const RECT& rect, int radius, COLORREF color,
                     int width, BYTE alpha = 255) {
    pinyin_ui::StrokeRoundedRect(graphics, rect, radius, color, width, alpha);
}

void FillCircle(Graphics& graphics, const RECT& rect, COLORREF color, BYTE alpha = 255) {
    pinyin_ui::FillCircle(graphics, rect, color, alpha);
}

HFONT CreateUiFont(int logicalPx, int weight, UINT dpi, const wchar_t* face = L"Microsoft YaHei UI") {
    return pinyin_ui::CreateUiFont(logicalPx, weight, dpi, face);
}

void DrawTextLine(HDC hdc,
                  const std::wstring& text,
                  RECT rect,
                  HFONT font,
                  COLORREF color,
                  UINT format = DT_LEFT | DT_VCENTER | DT_SINGLELINE) {
    pinyin_ui::DrawTextLine(hdc, text, rect, font, color, format);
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
    enum { GeneralPanel, AppearancePanel, FuzzyPanel, ShortcutsPanel, AboutPanel };

    HINSTANCE instance = nullptr;
    HWND hwnd = nullptr;
    HWND parent = nullptr;
    SettingsWindowCallbacks callbacks;
    ImeSettings settings;
    ImeSettings original;
    ThemePalette theme;
    UINT actualDpi = 96;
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
    int pageScrollY = 0;
    int pageScrollMax = 0;
    bool scrollbarDragging = false;
    int scrollbarDragOffset = 0;
    int dropdownOffset = 0;
    int dropdownCursor = 0;
    int pressedDropdownIndex = -1;
    POINT mousePt{-1, -1};
    bool trackingMouse = false;
    bool closeHover = false;
    bool closePressed = false;
    bool dirty = false;

    RECT closeRect{};
    RECT contentViewport{};
    RECT scrollbarTrack{};
    RECT scrollbarThumb{};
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
        RefreshTheme();
        statusColor = theme.success;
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

    void RefreshTheme() {
        theme = pinyin_theme::ResolveUiPalette(settings);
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

    bool ContentSupportsScroll() const { return panel == FuzzyPanel; }

    RECT ContentRect(int left, int top, int right, int bottom) const {
        return MakeRect(left, top - pageScrollY, right, bottom - pageScrollY, dpi);
    }

    void UpdateScrollMetrics() {
        contentViewport = MakeRect(kContentViewportLeft, kContentViewportTop,
                                   kContentViewportRight, kContentViewportBottom, dpi);
        scrollbarTrack = MakeRect(697, 112, 703, 468, dpi);
        const int viewportHeight = kContentViewportBottom - kContentViewportTop;
        const int contentHeight = ContentSupportsScroll() ? FuzzyContentHeightLogical() : 0;
        pageScrollMax = ContentSupportsScroll()
            ? (std::max)(0, contentHeight - kContentViewportBottom) : 0;
        pageScrollY = std::clamp(pageScrollY, 0, pageScrollMax);
        scrollbarThumb = {};
        if (pageScrollMax > 0) {
            const int trackHeight = scrollbarTrack.bottom - scrollbarTrack.top;
            const int totalHeight = (std::max)(1, contentHeight - kContentViewportTop);
            const int thumbHeight = (std::min)(trackHeight,
                (std::max)(S(24, dpi), MulDiv(trackHeight, S(viewportHeight, dpi),
                                              S(totalHeight, dpi))));
            const int travel = (std::max)(0, trackHeight - thumbHeight);
            const int thumbTop = scrollbarTrack.top +
                MulDiv(travel, pageScrollY, pageScrollMax);
            scrollbarThumb = RECT{scrollbarTrack.left, thumbTop,
                                  scrollbarTrack.right, thumbTop + thumbHeight};
        }
    }

    void SetPageScroll(int logicalOffset) {
        const int next = std::clamp(logicalOffset, 0, pageScrollMax);
        if (next == pageScrollY) return;
        pageScrollY = next;
        BuildLayout();
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    void EnsureFocusVisible() {
        if (!ContentSupportsScroll()) return;
        const UiControl* control = FindControl(static_cast<UiId>(focusId));
        if (!control) return;
        if (control->rect.top < contentViewport.top) {
            const int pixels = contentViewport.top - control->rect.top;
            const int logical = (pixels * 96 + static_cast<int>(dpi) - 1) / static_cast<int>(dpi);
            SetPageScroll(pageScrollY - logical);
        } else if (control->rect.bottom > contentViewport.bottom) {
            const int pixels = control->rect.bottom - contentViewport.bottom;
            const int logical = (pixels * 96 + static_cast<int>(dpi) - 1) / static_cast<int>(dpi);
            SetPageScroll(pageScrollY + logical);
        }
    }

    void RefitWindow(UINT actualDpiHint = 0, const RECT* placementHint = nullptr) {
        if (!hwnd) return;
        RECT current{};
        if (!GetWindowRect(hwnd, &current)) return;
        const RECT placement = placementHint ? *placementHint : current;
        const HMONITOR monitor = MonitorFromRect(&placement, MONITOR_DEFAULTTONEAREST);
        MONITORINFO monitorInfo{sizeof(monitorInfo)};
        if (!GetMonitorInfoW(monitor, &monitorInfo)) return;
        const UINT actual = actualDpiHint ? actualDpiHint
                                          : DpiHelper::GetDpiForWindowCompat(hwnd);
        WindowMetrics metrics = ComputeWindowMetrics(monitorInfo.rcWork, actual, false);
        const int desiredX = placementHint ? placementHint->left : current.left;
        const int desiredY = placementHint ? placementHint->top : current.top;
        const int minX = static_cast<int>(monitorInfo.rcWork.left);
        const int minY = static_cast<int>(monitorInfo.rcWork.top);
        const int maxX = static_cast<int>(monitorInfo.rcWork.right) - metrics.width;
        const int maxY = static_cast<int>(monitorInfo.rcWork.bottom) - metrics.height;
        metrics.x = std::clamp(desiredX, minX, (std::max)(minX, maxX));
        metrics.y = std::clamp(desiredY, minY, (std::max)(minY, maxY));
        actualDpi = metrics.actualDpi;
        dpi = metrics.uiDpi;
        SetWindowPos(hwnd, nullptr, metrics.x, metrics.y, metrics.width, metrics.height,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        RecreateResources();
        BuildLayout();
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    static UiId NavForPanel(int page) {
        switch (page) {
        case GeneralPanel: return NavGeneral;
        case AppearancePanel: return NavAppearance;
        case FuzzyPanel: return NavFuzzy;
        case ShortcutsPanel: return NavShortcuts;
        default: return NavAbout;
        }
    }

    void BuildLayout() {
        controls.clear();
        const int width = S(kBaseWindowWidth, dpi);
        const int height = S(kBaseWindowHeight, dpi);
        UpdateScrollMetrics();
        closeRect = MakeRect(680, 10, 708, 38, dpi);

        const int navYs[] = {80, 124, 168, 212, 256};
        const UiId navIds[] = {NavGeneral, NavAppearance, NavFuzzy, NavShortcuts, NavAbout};
        for (int i = 0; i < 5; ++i) {
            AddControl(navIds[i], UiKind::Nav,
                       MakeRect(16, navYs[i], 156, navYs[i] + 38, dpi), -1);
        }

        if (panel == GeneralPanel) {
            AddControl(InputModeControl, UiKind::Segment,
                       MakeRect(468, 142, 632, 170, dpi), panel);
            AddControl(DoubleSchemeControl, UiKind::Combo,
                       MakeRect(468, 176, 632, 204, dpi), panel,
                       settings.inputMode != InputMode::DoublePinyin);
            AddControl(ChinesePunctuationControl, UiKind::Switch,
                       MakeRect(224, 264, 650, 292, dpi), panel);
            AddControl(ConversionControl, UiKind::Combo,
                       MakeRect(284, 296, 456, 326, dpi), panel);
            AddControl(SmartCandidateEmojiControl, UiKind::Switch,
                       MakeRect(224, 330, 650, 358, dpi), panel);
            AddControl(SmartCandidateOthersControl, UiKind::Switch,
                       MakeRect(224, 362, 650, 390, dpi), panel);
            AddControl(EnableVModeControl, UiKind::Switch,
                       MakeRect(224, 394, 650, 422, dpi), panel);
        } else if (panel == AppearancePanel) {
            AddControl(SkinControl, UiKind::Combo,
                       MakeRect(282, 278, 414, 308, dpi), panel);
            AddControl(CustomColorControl, UiKind::ColorButton,
                       MakeRect(422, 278, 570, 308, dpi), panel);
            AddControl(FontNameControl, UiKind::Combo,
                       MakeRect(282, 314, 430, 344, dpi), panel);
            AddControl(FontSizeControl, UiKind::Combo,
                       MakeRect(496, 314, 596, 344, dpi), panel);
            AddControl(CandidateCountControl, UiKind::Combo,
                       MakeRect(334, 351, 416, 381, dpi), panel);
            AddControl(CandidateCompactnessControl, UiKind::Combo,
                       MakeRect(512, 351, 632, 381, dpi), panel);
            AddControl(ShowGearControl, UiKind::Switch,
                       MakeRect(224, 386, 430, 414, dpi), panel);
            AddControl(RoundedCornerControl, UiKind::Switch,
                       MakeRect(508, 386, 674, 414, dpi), panel);
            AddControl(VerticalLayoutControl, UiKind::Switch,
                       MakeRect(224, 418, 430, 446, dpi), panel);
            AddControl(FollowSystemThemeControl, UiKind::Switch,
                       MakeRect(508, 418, 674, 446, dpi), panel);
        } else if (panel == FuzzyPanel) {
            AddControl(FuzzySelectAllControl, UiKind::Button,
                       ContentRect(520, 114, 580, 142), panel);
            AddControl(FuzzyClearAllControl, UiKind::Button,
                       ContentRect(588, 114, 648, 142), panel);
            AddControl(FuzzyZControl, UiKind::Switch,
                       ContentRect(224, 142, 368, 170), panel);
            AddControl(FuzzyCControl, UiKind::Switch,
                       ContentRect(386, 142, 530, 170), panel);
            AddControl(FuzzySControl, UiKind::Switch,
                       ContentRect(224, 172, 368, 200), panel);
            AddControl(FuzzyNControl, UiKind::Switch,
                       ContentRect(386, 172, 530, 200), panel);
            AddControl(FuzzyRControl, UiKind::Switch,
                       ContentRect(224, 202, 368, 230), panel);
            AddControl(FuzzyAnAngControl, UiKind::Switch,
                       ContentRect(386, 202, 530, 230), panel);
            AddControl(FuzzyEnControl, UiKind::Switch,
                       ContentRect(224, 232, 368, 260), panel);
            AddControl(FuzzyInControl, UiKind::Switch,
                       ContentRect(386, 232, 530, 260), panel);
            AddControl(FuzzyFControl, UiKind::Switch,
                       ContentRect(224, 260, 368, 288), panel);
            AddControl(FuzzyHuangWangControl, UiKind::Switch,
                       ContentRect(386, 260, 530, 288), panel);
            AddControl(ManageDictionaryControl, UiKind::Button,
                       ContentRect(224, 342, 336, 372), panel);
            AddControl(MixedChineseEnglishControl, UiKind::Switch,
                       ContentRect(366, 342, 650, 372), panel);
            AddControl(AutoPinyinCorrectionControl, UiKind::Switch,
                       ContentRect(224, 378, 650, 406), panel);
            for (std::size_t i = 0; i < kProfessionalDictionaryCount; ++i) {
                const int column = static_cast<int>(i) % kProfessionalColumns;
                const int row = static_cast<int>(i) / kProfessionalColumns;
                const int top = kProfessionalRowsStart + row * kProfessionalRowHeight;
                const int left = column == 0 ? 224 : 464;
                const int right = column == 0 ? 448 : 678;
                AddControl(static_cast<UiId>(
                               static_cast<int>(ProfessionalDictionaryControlBase) +
                               static_cast<int>(i)),
                           UiKind::CheckBox,
                           ContentRect(left, top, right, top + kProfessionalControlHeight),
                           panel);
            }
        } else if (panel == ShortcutsPanel) {
            AddControl(ChineseEnglishCtrlSpaceControl, UiKind::Switch,
                       MakeRect(336, 134, 474, 162, dpi), panel, true);
            AddControl(ChineseEnglishShiftControl, UiKind::Switch,
                       MakeRect(480, 134, 564, 162, dpi), panel);
            AddControl(ChineseEnglishCtrlControl, UiKind::Switch,
                       MakeRect(570, 134, 650, 162, dpi), panel);
            AddControl(FullWidthHotkeyControl, UiKind::Switch,
                       MakeRect(560, 196, 650, 226, dpi), panel);
            AddControl(TraditionalHotkeyControl, UiKind::Switch,
                       MakeRect(560, 252, 650, 282, dpi), panel);
            AddControl(TraditionalLetterControl, UiKind::Combo,
                       MakeRect(468, 252, 528, 282, dpi), panel,
                       !settings.enableTraditionalHotkey);
            AddControl(PageUpDownControl, UiKind::Switch,
                       MakeRect(224, 376, 354, 404, dpi), panel);
            AddControl(PageMinusEqualsControl, UiKind::Switch,
                       MakeRect(366, 376, 496, 404, dpi), panel);
            AddControl(PageCommaPeriodControl, UiKind::Switch,
                       MakeRect(508, 376, 650, 404, dpi), panel);
            AddControl(PageBracketControl, UiKind::Switch,
                       MakeRect(224, 414, 354, 442, dpi), panel);
            AddControl(PageTabControl, UiKind::Switch,
                       MakeRect(366, 414, 520, 442, dpi), panel);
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
        if (!focusExists) focusId = static_cast<int>(NavForPanel(panel));
        RECT client{0, 0, width, height};
        if (hwnd) GetClientRect(hwnd, &client);
        HRGN region = CreateRoundRectRgn(0, 0, client.right + 1, client.bottom + 1,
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
        const wchar_t* labels[] = {L"常规输入", L"外观", L"词库", L"快捷键", L"关于"};
        const wchar_t* icons[] = {L"1", L"2", L"3", L"4", L"5"};
        const UiId ids[] = {NavGeneral, NavAppearance, NavFuzzy, NavShortcuts, NavAbout};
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
        case CandidateCompactnessControl:
            switch (settings.compactness) {
            case CandidateCompactness::Low: return L"低";
            case CandidateCompactness::High: return L"高";
            default: return L"中";
            }
        case TraditionalLetterControl:
            return std::wstring(1, static_cast<wchar_t>(
                settings.traditionalHotkeyLetter >= 'A' && settings.traditionalHotkeyLetter <= 'Z'
                    ? settings.traditionalHotkeyLetter : 'H'));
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
        } else if (id == CandidateCompactnessControl) {
            result = {L"低", L"中", L"高"};
        } else if (id == TraditionalLetterControl) {
            for (wchar_t letter = L'A'; letter <= L'Z'; ++letter) {
                result.emplace_back(1, letter);
            }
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
        }
        return result;
    }

    int ComboSelectedIndex(UiId id) const {
        switch (id) {
        case DoubleSchemeControl:
            return static_cast<int>(settings.doublePinyinScheme);
        case CandidateCountControl:
            return std::clamp(settings.candidateCount, 3, 9) - 3;
        case CandidateCompactnessControl: {
            const int value = static_cast<int>(settings.compactness);
            return value >= 0 && value <= 2 ? value : 1;
        }
        case TraditionalLetterControl: {
            const DWORD letter = settings.traditionalHotkeyLetter;
            return letter >= 'A' && letter <= 'Z' ? static_cast<int>(letter - 'A') : 7;
        }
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
        default:
            return 0;
        }
    }

    bool IsSwitchOn(UiId id) const {
        const int professionalIndex = ProfessionalDictionaryIndexFromId(static_cast<int>(id));
        if (professionalIndex >= 0) {
            return IsProfessionalDictionaryEnabled(
                settings.professionalDictionaryMask, static_cast<std::size_t>(professionalIndex));
        }
        switch (id) {
        case ChineseEnglishCtrlSpaceControl: return true;
        case ChineseEnglishShiftControl: return settings.chineseEnglishShiftHotkey;
        case ChineseEnglishCtrlControl: return settings.chineseEnglishCtrlHotkey;
        case FullWidthHotkeyControl: return settings.enableFullWidthHotkey;
        case TraditionalHotkeyControl: return settings.enableTraditionalHotkey;
        case VerticalLayoutControl: return settings.verticalLayout;
        case ChinesePunctuationControl: return settings.chinesePunctuation;
        case SmartCandidateEmojiControl: return settings.smartCandidateEmoji;
        case SmartCandidateOthersControl: return settings.smartCandidateOthers;
        case EnableVModeControl: return settings.enableVMode;
        case MixedChineseEnglishControl: return settings.mixedChineseEnglishInput;
        case AutoPinyinCorrectionControl: return settings.autoPinyinCorrection;
        case ShowGearControl: return settings.showSettingsGear;
        case RoundedCornerControl: return settings.roundedCorner;
        case FollowSystemThemeControl: return settings.followSystemTheme;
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
        default: return false;
        }
    }

    void SetSwitch(UiId id, bool value) {
        const int professionalIndex = ProfessionalDictionaryIndexFromId(static_cast<int>(id));
        if (professionalIndex >= 0) {
            const std::uint64_t bit = std::uint64_t{1} << professionalIndex;
            if (value) settings.professionalDictionaryMask |= bit;
            else settings.professionalDictionaryMask &= ~bit;
            settings.professionalDictionaryMask =
                NormalizeProfessionalDictionaryMask(settings.professionalDictionaryMask);
            return;
        }
        switch (id) {
        case ChineseEnglishCtrlSpaceControl: break;
        case ChineseEnglishShiftControl: settings.chineseEnglishShiftHotkey = value; break;
        case ChineseEnglishCtrlControl: settings.chineseEnglishCtrlHotkey = value; break;
        case FullWidthHotkeyControl: settings.enableFullWidthHotkey = value; break;
        case TraditionalHotkeyControl:
            settings.enableTraditionalHotkey = value;
            if (UiControl* letter = FindControl(TraditionalLetterControl)) {
                letter->disabled = !value;
            }
            break;
        case VerticalLayoutControl: settings.verticalLayout = value; break;
        case ChinesePunctuationControl: settings.chinesePunctuation = value; break;
        case SmartCandidateEmojiControl: settings.smartCandidateEmoji = value; break;
        case SmartCandidateOthersControl: settings.smartCandidateOthers = value; break;
        case EnableVModeControl: settings.enableVMode = value; break;
        case MixedChineseEnglishControl: settings.mixedChineseEnglishInput = value; break;
        case AutoPinyinCorrectionControl: settings.autoPinyinCorrection = value; break;
        case ShowGearControl: settings.showSettingsGear = value; break;
        case RoundedCornerControl: settings.roundedCorner = value; break;
        case FollowSystemThemeControl: settings.followSystemTheme = value; break;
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
        default: break;
        }
    }

    std::wstring SwitchLabel(UiId id) const {
        const int professionalIndex = ProfessionalDictionaryIndexFromId(static_cast<int>(id));
        if (professionalIndex >= 0) {
            return kProfessionalDictionaries[professionalIndex].displayName;
        }
        switch (id) {
        case ChineseEnglishCtrlSpaceControl: return L"Ctrl + 空格键";
        case ChineseEnglishShiftControl: return L"Shift";
        case ChineseEnglishCtrlControl: return L"Ctrl";
        case FullWidthHotkeyControl: return L"启用";
        case TraditionalHotkeyControl: return L"启用";
        case VerticalLayoutControl: return L"竖排候选框";
        case ChinesePunctuationControl: return L"中文标点";
        case SmartCandidateEmojiControl: return L"智能候选emoji符号";
        case SmartCandidateOthersControl: return L"智能候选月份偏旁叠字等";
        case EnableVModeControl: return L"开启V模式";
        case MixedChineseEnglishControl: return L"中英文混合输入";
        case AutoPinyinCorrectionControl: return L"自动拼音纠错";
        case ShowGearControl: return L"显示设置齿轮";
        case RoundedCornerControl: return L"圆角候选框";
        case FollowSystemThemeControl: return L"跟随系统深浅色";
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
        default: return L"";
        }
    }

    void DrawSwitch(HDC hdc, const UiControl& control) {
        const bool checked = IsSwitchOn(control.id);
        const bool hovered = hoverId == control.id;
        const bool focused = focusId == control.id;
        const bool darkTheme = Luminance(theme.window) < 128;
        COLORREF labelColor = control.disabled
            ? (checked ? MixColor(theme.text, theme.group, 20) : theme.muted)
            : theme.text;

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
            : pinyin_ui::OffControlFill(theme.control, theme.text, darkTheme);
        if (!checked && hovered && !control.disabled) {
            trackColor = MixColor(trackColor, theme.accent, 18);
        }
        COLORREF trackOutline = pinyin_ui::ControlOutlineColor(
            trackColor, theme.text, darkTheme);
        COLORREF knobColor = theme.control;
        if (control.disabled) {
            if (checked) {
                // Disabled but selected controls must still read as "on". Use a
                // darkened accent instead of the near-background disabled fill.
                trackColor = MixColor(theme.accent, RGB(0, 0, 0), 38);
                knobColor = pinyin_ui::DisabledControlKnob(
                    theme.control, theme.text, darkTheme);
            } else {
                trackColor = pinyin_ui::DisabledControlFill(
                    theme.disabled, theme.text, darkTheme);
                knobColor = MixColor(theme.control, theme.group, 25);
            }
            trackOutline = pinyin_ui::ControlOutlineColor(
                trackColor, theme.text, darkTheme);
        }
        {
            Graphics graphics(hdc);
            graphics.SetSmoothingMode(SmoothingModeAntiAlias);
            FillRoundRect(graphics, track, (track.bottom - track.top) / 2, trackColor);
            StrokeRoundRect(graphics, track, (track.bottom - track.top) / 2,
                            trackOutline, S(1, dpi));
            int knobSize = S(14, dpi);
            int knobX = checked ? track.right - knobSize - S(3, dpi) : track.left + S(3, dpi);
            RECT knob{knobX, track.top + S(3, dpi), knobX + knobSize, track.top + S(3, dpi) + knobSize};
            FillCircle(graphics, knob, knobColor);
            Pen knobPen(ToColor(MixColor(knobColor, theme.text, darkTheme ? 22 : 14)),
                        static_cast<REAL>(S(1, dpi)));
            graphics.DrawEllipse(&knobPen, knob.left, knob.top,
                                 knob.right - knob.left - 1,
                                 knob.bottom - knob.top - 1);
        }
        if (focused) {
            RECT focus{control.rect.left, control.rect.top + S(3, dpi),
                       track.right + S(3, dpi), control.rect.bottom - S(3, dpi)};
            DrawFocusRect(hdc, &focus);
        }
    }

    void DrawCheckBox(HDC hdc, const UiControl& control) {
        const bool checked = IsSwitchOn(control.id);
        const bool hovered = hoverId == control.id;
        const bool focused = focusId == control.id;
        const int boxSize = S(17, dpi);
        const int top = control.rect.top + ((control.rect.bottom - control.rect.top) - boxSize) / 2;
        RECT box{control.rect.left, top, control.rect.left + boxSize, top + boxSize};
        {
            Graphics graphics(hdc);
            graphics.SetSmoothingMode(SmoothingModeAntiAlias);
            const COLORREF fill = checked
                ? (hovered ? theme.accentHover : theme.accent)
                : (hovered ? theme.controlHover : theme.control);
            const COLORREF outline = checked
                ? (hovered ? theme.accentHover : theme.accent)
                : (hovered ? theme.accent : theme.borderStrong);
            FillRoundRect(graphics, box, S(4, dpi), fill);
            StrokeRoundRect(graphics, box, S(4, dpi), outline, S(1, dpi));
            if (checked) {
                Pen check(ToColor(theme.onAccent), static_cast<REAL>(S(2, dpi)));
                graphics.DrawLine(&check, box.left + S(4, dpi),
                                  (box.top + box.bottom) / 2,
                                  box.left + S(7, dpi),
                                  box.bottom - S(4, dpi));
                graphics.DrawLine(&check, box.left + S(7, dpi),
                                  box.bottom - S(4, dpi),
                                  box.right - S(3, dpi),
                                  box.top + S(4, dpi));
            }
        }
        RECT labelRect{box.right + S(8, dpi), control.rect.top,
                       control.rect.right, control.rect.bottom};
        DrawTextLine(hdc, SwitchLabel(control.id), labelRect,
                     hovered ? fontBold : fontBody,
                     control.disabled ? theme.muted : theme.text,
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        if (focused) {
            RECT focus = control.rect;
            InflateRect(&focus, -S(2, dpi), -S(2, dpi));
            DrawFocusRect(hdc, &focus);
        }
    }

    void DrawSegment(HDC hdc, const UiControl& control) {
        RECT outer = control.rect;
        {
            Graphics graphics(hdc);
            graphics.SetSmoothingMode(SmoothingModeAntiAlias);
            FillRoundRect(graphics, outer, S(7, dpi), theme.control);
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
        COLORREF fill = control.disabled ? theme.disabled : theme.control;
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
        COLORREF fill = theme.control;
        COLORREF border = theme.borderStrong;
        COLORREF text = theme.text;
        if (hovered) fill = theme.controlHover;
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
                          control.id == FuzzyClearAllControl ? L"清空" : L"",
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
            FillRoundRect(graphics, rect, S(6, dpi), theme.control);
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
        case UiKind::Button: DrawButton(hdc, control); break;
        case UiKind::ColorButton: DrawColorButton(hdc, control); break;
        case UiKind::Link: DrawLink(hdc, control); break;
        case UiKind::CheckBox: DrawCheckBox(hdc, control); break;
        case UiKind::Nav: break;
        }
    }

    void DrawCheckerboard(HDC hdc) {
        RECT board = previewBoardRect;
        Graphics graphics(hdc);
        graphics.SetSmoothingMode(SmoothingModeAntiAlias);
        FillRoundRect(graphics, board, S(8, dpi), theme.group);
        GraphicsPath clip;
        AddRoundRect(clip, board, S(8, dpi));
        graphics.SetClip(&clip);
        const int tile = S(9, dpi);
        SolidBrush a(ToColor(theme.checkerA));
        SolidBrush b(ToColor(theme.checkerB));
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
        const ImeSettings resolved = pinyin_theme::ResolveCandidateSettings(settings);
        CandidateRenderOptions options;
        options.settings = &resolved;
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
        DrawSectionHeader(hdc, L"常规输入", L"配置拼音方案与基础输入行为");
        DrawCard(hdc, MakeRect(208, 112, 684, 228, dpi));
        DrawTextLine(hdc, L"输入方案", MakeRect(224, 120, 420, 142, dpi),
                     fontBold, theme.text, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DrawTextLine(hdc, L"输入方式", MakeRect(224, 142, 400, 170, dpi),
                     fontBody, theme.muted, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DrawTextLine(hdc, L"双拼方案", MakeRect(224, 176, 400, 204, dpi),
                     fontBody, settings.inputMode == InputMode::DoublePinyin ? theme.muted : theme.disabled,
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DrawTextLine(hdc, settings.inputMode == InputMode::DoublePinyin
                          ? L"选中方案后立即生效"
                          : L"切换到“双拼”后可选",
                     MakeRect(430, 204, 632, 222, dpi), fontTiny, theme.muted,
                     DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

        DrawCard(hdc, MakeRect(208, 234, 684, 444, dpi));
        DrawTextLine(hdc, L"输入行为", MakeRect(224, 240, 450, 262, dpi),
                     fontBold, theme.text, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DrawTextLine(hdc, L"繁体", MakeRect(224, 296, 276, 326, dpi),
                     fontBody, theme.text, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DrawTextLine(hdc, L"全拼输入v，双拼输入Shift+V，可键入各种特殊符号",
                     MakeRect(224, 422, 650, 440, dpi), fontTiny, theme.muted,
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }

    void DrawAppearancePanel(HDC hdc) {
        DrawSectionHeader(hdc, L"外观", L"主题、字体、候选数量与候选窗口布局会即时反映到预览");
        DrawCandidatePreview(hdc);
        DrawCard(hdc, MakeRect(208, 264, 684, 456, dpi));
        DrawTextLine(hdc, L"皮肤", MakeRect(224, 272, 252, 308, dpi),
                     fontBody, theme.text, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DrawTextLine(hdc, L"字体", MakeRect(224, 308, 248, 344, dpi),
                     fontBody, theme.text, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DrawTextLine(hdc, L"字号", MakeRect(454, 308, 484, 344, dpi),
                     fontBody, theme.text, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DrawTextLine(hdc, L"候选词数量", MakeRect(224, 351, 324, 381, dpi),
                     fontBody, theme.text, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DrawTextLine(hdc, L"紧凑程度", MakeRect(436, 351, 512, 381, dpi),
                     fontBody, theme.text, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    }

    void DrawFuzzyPanel(HDC hdc) {
        DrawSectionHeader(hdc, L"词库", L"管理模糊音、用户词典、中英文混合与专业词库");
        const int y = pageScrollY;
        const int saved = SaveDC(hdc);
        IntersectClipRect(hdc, contentViewport.left, contentViewport.top,
                          contentViewport.right, contentViewport.bottom);

        DrawCard(hdc, MakeRect(208, 108 - y, 684, 288 - y, dpi));
        DrawTextLine(hdc, L"模糊音", MakeRect(224, 114 - y, 360, 138 - y, dpi),
                     fontBold, theme.text, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DrawTextLine(hdc, L"快捷操作", MakeRect(410, 114 - y, 500, 138 - y, dpi),
                     fontSmall, theme.muted, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);

        DrawCard(hdc, MakeRect(208, 300 - y, 684, 456 - y, dpi));
        DrawTextLine(hdc, L"词库与输入", MakeRect(224, 308 - y, 420, 332 - y, dpi),
                     fontBold, theme.text, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DrawTextLine(hdc, L"用户词典使用制表符分隔：拼音、词语、频率",
                     MakeRect(224, 416 - y, 650, 440 - y, dpi), fontTiny, theme.muted,
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

        const int professionalTop = kProfessionalCardTop - y;
        const int professionalBottom = ProfessionalCardBottomLogical() - y;
        DrawCard(hdc, MakeRect(208, professionalTop, 684, professionalBottom, dpi));
        DrawTextLine(hdc, L"专业词库",
                     MakeRect(224, professionalTop + 6, 360, professionalTop + 30, dpi),
                     fontBold, theme.text, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DrawTextLine(hdc, L"勾选后立即生效；安装时已预编译到 ProgramData",
                     MakeRect(224, professionalTop + 26, 650, professionalTop + 46, dpi),
                     fontTiny, theme.muted,
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        RestoreDC(hdc, saved);
    }

    void DrawShortcutsPanel(HDC hdc) {
        DrawSectionHeader(hdc, L"快捷键", L"模式切换与候选词选择按键，修改后立即生效");
        DrawTextLine(hdc, L"模式切换", MakeRect(224, 110, 360, 130, dpi),
                     fontBold, theme.text, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        DrawCard(hdc, MakeRect(208, 128, 684, 184, dpi));
        DrawTextLine(hdc, L"中/英文切换", MakeRect(224, 134, 342, 162, dpi),
                     fontBody, theme.text, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        DrawCard(hdc, MakeRect(208, 190, 684, 240, dpi));
        DrawTextLine(hdc, L"全/半角切换", MakeRect(224, 196, 342, 220, dpi),
                     fontBody, theme.text, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DrawTextLine(hdc, L"Shift + 空格键", MakeRect(224, 216, 342, 236, dpi),
                     fontTiny, theme.muted, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        DrawCard(hdc, MakeRect(208, 246, 684, 300, dpi));
        DrawTextLine(hdc, L"简/繁体中文切换", MakeRect(224, 252, 342, 280, dpi),
                     fontBody, theme.text, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DrawTextLine(hdc, L"Ctrl + Shift +", MakeRect(344, 252, 460, 282, dpi),
                     fontTiny, theme.muted, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

        DrawTextLine(hdc, L"候选词选择", MakeRect(224, 328, 360, 348, dpi),
                     fontBold, theme.text, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DrawCard(hdc, MakeRect(208, 346, 684, 446, dpi));
        DrawTextLine(hdc, L"翻页", MakeRect(224, 352, 286, 374, dpi),
                     fontBody, theme.text, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    }

    void DrawAboutPanel(HDC hdc) {
        DrawSectionHeader(hdc, L"关于", L"作者、项目主页与开源说明");
        DrawCard(hdc, MakeRect(208, 108, 684, 400, dpi));

        RECT avatarRect = MakeRect(410, 120, 482, 192, dpi);
        Graphics graphics(hdc);
        graphics.SetSmoothingMode(SmoothingModeAntiAlias);
        FillCircle(graphics, avatarRect, theme.control);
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
        DrawTextLine(hdc, std::wstring(L"极简拼音输入法 ") + PINYINIME_VERSION, MakeRect(480, 484, 696, 518, dpi),
                     fontTiny, theme.muted, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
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
                         theme.onAccent, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
        DrawTextLine(hdc, L"极简拼音输入法", MakeRect(52, 7, 220, 27, dpi),
                     fontBold, theme.text, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DrawTextLine(hdc, L"设置", MakeRect(52, 24, 220, 39, dpi),
                     fontTiny, theme.muted, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        const bool hovered = PointInRect(closeRect, mousePt);
        if (hovered || closePressed) {
            FillRoundRect(graphics, closeRect, S(6, dpi),
                          closePressed ? theme.danger : theme.dangerSoft);
        }
        Pen pen(ToColor(hovered ? theme.danger : theme.muted), static_cast<REAL>(S(1, dpi)));
        const int cx = (closeRect.left + closeRect.right) / 2;
        const int cy = (closeRect.top + closeRect.bottom) / 2;
        const int r = S(5, dpi);
        graphics.DrawLine(&pen, cx - r, cy - r, cx + r, cy + r);
        graphics.DrawLine(&pen, cx + r, cy - r, cx - r, cy + r);
    }

    void DrawScrollbar(HDC hdc) {
        if (pageScrollMax <= 0) return;
        Graphics graphics(hdc);
        graphics.SetSmoothingMode(SmoothingModeAntiAlias);
        const bool hovered = PointInRect(scrollbarTrack, mousePt);
        const COLORREF thumbColor = scrollbarDragging
            ? theme.accent
            : (hovered ? theme.borderStrong : MixColor(theme.borderStrong, theme.accent, 28));
        FillRoundRect(graphics, scrollbarTrack, S(3, dpi), theme.border);
        FillRoundRect(graphics, scrollbarThumb, S(3, dpi), thumbColor);
    }

    void DrawWindow(HDC hdc) {
        RECT client{0, 0, S(kBaseWindowWidth, dpi), S(kBaseWindowHeight, dpi)};
        if (hwnd) GetClientRect(hwnd, &client);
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
        else if (panel == ShortcutsPanel) DrawShortcutsPanel(hdc);
        else DrawAboutPanel(hdc);

        if (panel == FuzzyPanel) {
            const int saved = SaveDC(hdc);
            IntersectClipRect(hdc, contentViewport.left, contentViewport.top,
                              contentViewport.right, contentViewport.bottom);
            for (const auto& control : controls) {
                if (control.kind != UiKind::Nav) DrawControl(hdc, control);
            }
            RestoreDC(hdc, saved);
            DrawScrollbar(hdc);
        } else {
            for (const auto& control : controls) {
                if (control.kind != UiKind::Nav) DrawControl(hdc, control);
            }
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
        const int minWidth = openDropdownId == TraditionalLetterControl ? S(76, dpi) : S(150, dpi);
        const int width = std::max<int>(static_cast<int>(control->rect.right - control->rect.left), minWidth);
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
        FillRoundRect(graphics, popupRect, S(8, dpi), theme.control);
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
                FillRoundRect(graphics, row, S(5, dpi), selected ? theme.accentSoft : theme.controlHover);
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
            FillRoundRect(graphics, rail, S(1, dpi), theme.border);
            FillRoundRect(graphics, thumb, S(1, dpi), theme.borderStrong);
        }
    }

    UiControl* HitTestControl(POINT pt) {
        for (auto it = controls.rbegin(); it != controls.rend(); ++it) {
            if (it->disabled || !PointInRect(it->rect, pt)) continue;
            if (it->panel == panel && !PointInRect(contentViewport, pt)) {
                return nullptr;
            }
            return &*it;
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
        RefreshTheme();
        statusColor = theme.success;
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
        case CandidateCompactnessControl:
            if (index >= 0 && index <= 2) {
                settings.compactness = static_cast<CandidateCompactness>(index);
            }
            break;
        case TraditionalLetterControl:
            if (index >= 0 && index < 26) {
                settings.traditionalHotkeyLetter = static_cast<DWORD>('A' + index);
            }
            break;
        case ConversionControl:
            if (index >= 0 && index <= static_cast<int>(ChineseConversion::TaiwanPhrases)) {
                settings.conversion = static_cast<ChineseConversion>(index);
                if (settings.conversion != ChineseConversion::None) {
                    settings.conversionHotkeyTarget = settings.conversion;
                }
            }
            break;
        case SkinControl:
            if (index >= 0 && index < PinyinSettings::SKIN_COUNT) {
                settings.followSystemTheme = false;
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
            id == CandidateCompactnessControl ||
            id == ConversionControl || id == TraditionalLetterControl ||
            id == FontNameControl || id == FontSizeControl) {
            int count = static_cast<int>(ComboItems(id).size());
            if (count <= 0) return;
            int next = ComboSelectedIndex(id) + (delta > 0 ? 1 : -1);
            if (next < 0) next = count - 1;
            if (next >= count) next = 0;
            ApplyComboIndex(id, next);
            return;
        }
        if (control->kind == UiKind::Switch || control->kind == UiKind::CheckBox) {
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
        settings.followSystemTheme = false;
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
        const int professionalIndex = ProfessionalDictionaryIndexFromId(static_cast<int>(id));
        if (professionalIndex >= 0) {
            SetSwitch(id, !IsSwitchOn(id));
            OnSettingChanged();
            return;
        }
        switch (id) {
        case NavGeneral:
        case NavAppearance:
        case NavFuzzy:
        case NavShortcuts:
        case NavAbout:
            panel = id == NavGeneral ? GeneralPanel :
                    id == NavAppearance ? AppearancePanel :
                    id == NavFuzzy ? FuzzyPanel :
                    id == NavShortcuts ? ShortcutsPanel : AboutPanel;
            focusId = id;
            pageScrollY = 0;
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
        case CandidateCompactnessControl:
        case TraditionalLetterControl:
        case SkinControl:
        case FontNameControl:
        case FontSizeControl:
            OpenDropdown(id);
            return;
        case CustomColorControl:
            ChooseAccentColor();
            return;
        case ChineseEnglishCtrlSpaceControl:
            return;
        case ChineseEnglishShiftControl:
        case ChineseEnglishCtrlControl:
        case FullWidthHotkeyControl:
        case TraditionalHotkeyControl:
        case VerticalLayoutControl:
        case ChinesePunctuationControl:
        case SmartCandidateEmojiControl:
        case SmartCandidateOthersControl:
        case EnableVModeControl:
        case MixedChineseEnglishControl:
        case AutoPinyinCorrectionControl:
        case ShowGearControl:
        case RoundedCornerControl:
        case FollowSystemThemeControl:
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
            SetSwitch(id, !IsSwitchOn(id));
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
        case RestoreDefaultsControl:
            if (MessageBoxW(hwnd, L"将所有设置恢复为默认值？", L"恢复默认",
                            MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES) {
                settings.resetToDefaults();
                selectedSkin = PinyinSettings::SKIN_COUNT - 1;
                focusId = static_cast<int>(NavForPanel(panel));
                pageScrollY = 0;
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
        order.push_back(NavShortcuts);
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
        EnsureFocusVisible();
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

        if (panel == FuzzyPanel) {
            if (key == VK_PRIOR || key == VK_NEXT) {
                const int focusedProfessional =
                    ProfessionalDictionaryIndexFromId(focusId);
                if (focusedProfessional >= 0) {
                    const int count = static_cast<int>(kProfessionalDictionaryCount);
                    const int next = std::clamp(
                        focusedProfessional + (key == VK_PRIOR ? -16 : 16),
                        0, count - 1);
                    focusId = static_cast<int>(ProfessionalDictionaryControlBase) + next;
                    EnsureFocusVisible();
                    InvalidateRect(hwnd, nullptr, FALSE);
                } else {
                    SetPageScroll(pageScrollY + (key == VK_PRIOR ? -260 : 260));
                }
                return;
            }
            const int professionalIndex =
                ProfessionalDictionaryIndexFromId(focusId);
            if (professionalIndex >= 0) {
                bool handled = true;
                int next = professionalIndex;
                const int count = static_cast<int>(kProfessionalDictionaryCount);
                switch (key) {
                case VK_LEFT:
                    if (next % kProfessionalColumns != 0) --next;
                    break;
                case VK_RIGHT:
                    if (next % kProfessionalColumns != kProfessionalColumns - 1 &&
                        next + 1 < count) {
                        ++next;
                    }
                    break;
                case VK_UP:
                    next = (std::max)(0, next - kProfessionalColumns);
                    break;
                case VK_DOWN:
                    next = (std::min)(count - 1, next + kProfessionalColumns);
                    break;
                case VK_HOME:
                    next = 0;
                    break;
                case VK_END:
                    next = count - 1;
                    break;
                case VK_RETURN:
                case VK_SPACE:
                    SetSwitch(static_cast<UiId>(focusId),
                              !IsSwitchOn(static_cast<UiId>(focusId)));
                    OnSettingChanged();
                    return;
                default:
                    handled = false;
                    break;
                }
                if (handled) {
                    if (next != professionalIndex) {
                        focusId = static_cast<int>(ProfessionalDictionaryControlBase) + next;
                        EnsureFocusVisible();
                        InvalidateRect(hwnd, nullptr, FALSE);
                    }
                    return;
                }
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
        if (scrollbarDragging && pageScrollMax > 0) {
            const int trackHeight = scrollbarTrack.bottom - scrollbarTrack.top;
            const int thumbHeight = scrollbarThumb.bottom - scrollbarThumb.top;
            const int travel = (std::max)(1, trackHeight - thumbHeight);
            const int thumbTop = std::clamp(pt.y - scrollbarDragOffset,
                                            scrollbarTrack.top,
                                            scrollbarTrack.bottom - thumbHeight);
            SetPageScroll(MulDiv(thumbTop - scrollbarTrack.top, pageScrollMax, travel));
            return;
        }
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
        if (pageScrollMax > 0 && PointInRect(scrollbarTrack, pt)) {
            const int trackHeight = scrollbarTrack.bottom - scrollbarTrack.top;
            const int thumbHeight = scrollbarThumb.bottom - scrollbarThumb.top;
            const int travel = (std::max)(1, trackHeight - thumbHeight);
            if (PointInRect(scrollbarThumb, pt)) {
                scrollbarDragOffset = pt.y - scrollbarThumb.top;
            } else {
                scrollbarDragOffset = thumbHeight / 2;
                const int thumbTop = std::clamp(pt.y - scrollbarDragOffset,
                                                scrollbarTrack.top,
                                                scrollbarTrack.bottom - thumbHeight);
                pageScrollY = std::clamp(
                    MulDiv(thumbTop - scrollbarTrack.top, pageScrollMax, travel),
                    0, pageScrollMax);
            }
            scrollbarDragging = true;
            SetCapture(hwnd);
            BuildLayout();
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
        if (scrollbarDragging) {
            scrollbarDragging = false;
            ReleaseCapture();
            InvalidateRect(hwnd, nullptr, FALSE);
            return;
        }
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

        case WM_DPICHANGED:
            self->RefitWindow(HIWORD(wParam), reinterpret_cast<const RECT*>(lParam));
            return 0;

        case WM_DISPLAYCHANGE:
            self->RefitWindow();
            return 0;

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
                    self->HitTestDropdownItem(pt) >= 0 ||
                    (self->pageScrollMax > 0 && PointInRect(self->scrollbarTrack, pt))) {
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
            const int wheel = GET_WHEEL_DELTA_WPARAM(wParam);
            if (self->openDropdownId) {
                const int delta = wheel > 0 ? -1 : 1;
                int visible = self->DropdownVisibleRows();
                int maxOffset = std::max(0, static_cast<int>(self->popupItems.size()) - visible);
                self->dropdownOffset = std::clamp(self->dropdownOffset + delta * 2, 0, maxOffset);
                InvalidateRect(hwnd, nullptr, FALSE);
            } else if (self->pageScrollMax > 0 && wheel != 0) {
                POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
                ScreenToClient(hwnd, &pt);
                if (PointInRect(self->contentViewport, pt)) {
                    const int steps = wheel / WHEEL_DELTA;
                    const int delta = steps != 0 ? steps : (wheel > 0 ? 1 : -1);
                    self->SetPageScroll(self->pageScrollY -
                        delta * 3 * kProfessionalRowHeight);
                }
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
            self->RefreshTheme();
            self->selectedSkin = self->FindMatchingSkin();
            self->BuildLayout();
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;

        case WM_THEMECHANGED:
        case WM_SETTINGCHANGE:
            self->RefreshTheme();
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

void SettingsWindow::refreshExisting() {
    HWND existing = FindWindowW(kSettingsClass, kSettingsTitle);
    if (existing) {
        PostMessageW(existing, kRefreshPreviewMessage, 0, 0);
    }
}

void SettingsWindow::show(HINSTANCE instance, HWND parent, SettingsWindowCallbacks callbacks,
                          bool isolatedPreview) {
    if (!isolatedPreview && activateExisting()) return;
    pinyin_emoji::initialize(pinyin_paths::JoinPath(
        pinyin_paths::ModuleDirectoryW(instance), L"cn_dicts\\Twemoji.Mozilla.ttf"));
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
    if (!GetCursorPos(&anchor)) anchor = POINT{0, 0};
    const HMONITOR monitor = MonitorFromPoint(anchor, MONITOR_DEFAULTTONEAREST);
    MONITORINFO monitorInfo{sizeof(monitorInfo)};
    RECT work{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    if (GetMonitorInfoW(monitor, &monitorInfo)) work = monitorInfo.rcWork;
    const UINT actualDpi = DpiHelper::GetDpiForPoint(anchor);
    const WindowMetrics metrics = ComputeWindowMetrics(work, actualDpi, true);
    self->actualDpi = metrics.actualDpi;
    self->dpi = metrics.uiDpi;

    HWND hwnd = CreateWindowExW(WS_EX_APPWINDOW,
        kSettingsClass, kSettingsTitle, WS_POPUP | WS_CLIPCHILDREN,
        metrics.x, metrics.y, metrics.width, metrics.height,
        parent, nullptr, instance, self);
    if (!hwnd) {
        delete self;
        return;
    }

    SetWindowPos(hwnd, nullptr, metrics.x, metrics.y, metrics.width, metrics.height,
                 SWP_SHOWWINDOW | SWP_NOACTIVATE);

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
