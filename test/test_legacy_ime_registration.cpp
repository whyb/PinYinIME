#include <cstdio>
#include <string>
#include <vector>

#include "tsf_registration.h"

namespace {

using pinyin_tsf::LegacyImeRegistrationState;

bool Check(bool condition, const char* message) {
    if (condition) {
        std::printf("PASS: %s\n", message);
        return true;
    }
    std::fprintf(stderr, "FAIL: %s\n", message);
    return false;
}

LegacyImeRegistrationState State(const wchar_t* klid, const wchar_t* file,
                                 bool runtime_matches,
                                 bool migration_generation_current = true) {
    LegacyImeRegistrationState state;
    state.klid = klid;
    state.ime_file = file;
    state.current_migration_generation = migration_generation_current;
    state.runtime_file_matches_current = runtime_matches;
    return state;
}

}  // namespace

int wmain() {
    using pinyin_tsf::LegacyImeUsesCurrentFile;
    using pinyin_tsf::NormalizeLegacyImeKlidValue;
    using pinyin_tsf::SelectLegacyImeKlid;
    using pinyin_tsf::SelectReusableLegacyImeKlid;

    bool ok = true;
    ok &= Check(LegacyImeUsesCurrentFile(L"PinyinIMEIMMx86.ime"),
                "current IME filename is reusable");
    ok &= Check(LegacyImeUsesCurrentFile(
                    L"C:\\Windows\\SysWOW64\\PinyinIMEIMMx86.ime"),
                "full current IME path is reusable");
    ok &= Check(!LegacyImeUsesCurrentFile(L"PinyinIMEIMM32.ime"),
                "legacy IME filename is not reusable");

    const auto oldFileKey =
        State(L"E02D0804", L"PinyinIMEIMM32.ime", true);
    ok &= Check(SelectReusableLegacyImeKlid({oldFileKey}).empty(),
                "legacy filename forces KLID migration");

    const auto staleRuntimeKey =
        State(L"E02D0804", L"PinyinIMEIMMx86.ime", false);
    ok &= Check(SelectReusableLegacyImeKlid({staleRuntimeKey}).empty(),
                "stale runtime filename forces KLID migration");

    const auto oldGenerationKey =
        State(L"E02D0804", L"PinyinIMEIMMx86.ime", true, false);
    ok &= Check(SelectReusableLegacyImeKlid({oldGenerationKey}).empty(),
                "pre-migration registration forces one-time KLID migration");

    const auto currentKey =
        State(L"E02D0804", L"PinyinIMEIMMx86.ime", true);
    ok &= Check(SelectReusableLegacyImeKlid({currentKey}) == L"E02D0804",
                "verified current KLID is reused");

    const auto fallbackKey =
        State(L"E02C0804", L"PinyinIMEIMMx86.ime", true);
    const auto preferredKey =
        State(L"E02E0804", L"PinyinIMEIMMx86.ime", true);
    ok &= Check(SelectReusableLegacyImeKlid({fallbackKey, preferredKey}) ==
                    L"E02E0804",
                "preferred verified KLID wins over another reusable KLID");

    ok &= Check(SelectLegacyImeKlid({}) == L"E02E0804",
                "fresh install uses the new preferred KLID");
    ok &= Check(SelectLegacyImeKlid({L"E02D0804"}) == L"E02E0804",
                "migration avoids the retired KLID");
    ok &= Check(SelectLegacyImeKlid({L"e02e0804", L"E02B0804"}) ==
                    L"E02C0804",
                "migration skips every reserved KLID case-insensitively");
    ok &= Check(SelectLegacyImeKlid(
                    {L"E02E0804", L"E02B0804", L"E02C0804"}) ==
                    L"E02F0804",
                "allocation never returns the retired E02D0804 slot");

    std::wstring normalized;
    ok &= Check(NormalizeLegacyImeKlidValue(L"0804:e02d0804", &normalized) &&
                    normalized == L"E02D0804",
                "profile KLID value normalizes for reservation");
    ok &= Check(NormalizeLegacyImeKlidValue(L"0xE02D0804", &normalized) &&
                    normalized == L"E02D0804",
                "prefixed KLID value normalizes for reservation");
    ok &= Check(!NormalizeLegacyImeKlidValue(L"not-a-klid", &normalized),
                "unrelated input methods are not mistaken for legacy KLIDs");

    if (ok) std::puts("legacy IMM32 registration migration tests passed");
    return ok ? 0 : 1;
}
