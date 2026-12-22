#pragma once
// shared/professional_dictionaries.h — Stable catalog and 49-bit selection mask
// for WhybPinyinDict professional dictionaries.
//
// The order of this table is part of settings.json compatibility: bit N maps
// to kProfessionalDictionaries[N]. Never reorder existing entries. New entries
// must be appended and the all-mask/count updated together.

#include <cstddef>
#include <cstdint>

struct ProfessionalDictionaryInfo {
    const wchar_t* displayName;
    const wchar_t* sourceFileName;
    const wchar_t* compiledFileName;
};

inline constexpr ProfessionalDictionaryInfo kProfessionalDictionaries[] = {
    {L"电子工程",       L"ElectronicEngineering.tsv",             L"ElectronicEngineering.bin"},
    {L"游戏",           L"Game.tsv",                              L"Game.bin"},
    {L"计算机科学",     L"ComputerScience.tsv",                   L"ComputerScience.bin"},
    {L"生物化学",       L"Biochemistry.tsv",                      L"Biochemistry.bin"},
    {L"影视",           L"TVAndMovie.tsv",                        L"TVAndMovie.bin"},
    {L"自动化",         L"Automation.tsv",                        L"Automation.bin"},
    {L"测绘学",         L"StudyofSurveyAndDrawing.tsv",           L"StudyofSurveyAndDrawing.bin"},
    {L"船舶工程",       L"ShipEngineer.tsv",                      L"ShipEngineer.bin"},
    {L"大气科学",       L"AtmosphericSciences.tsv",               L"AtmosphericSciences.bin"},
    {L"地理信息系统",   L"GeographicInformationSystem.tsv",       L"GeographicInformationSystem.bin"},
    {L"地理学",         L"Geography.tsv",                         L"Geography.bin"},
    {L"地球物理学",     L"Geophysics.tsv",                        L"Geophysics.bin"},
    {L"地质学",         L"Geology.tsv",                           L"Geology.bin"},
    {L"电力",           L"ElectricPower.tsv",                     L"ElectricPower.bin"},
    {L"电气工程",       L"ElectricalEngineering.tsv",             L"ElectricalEngineering.bin"},
    {L"动物学",         L"Zoology.tsv",                           L"Zoology.bin"},
    {L"公路运输技术",   L"HighwayTransportationTechnology.tsv",   L"HighwayTransportationTechnology.bin"},
    {L"古生物学",       L"Paleontology.tsv",                      L"Paleontology.bin"},
    {L"海洋学",         L"Oceanography.tsv",                      L"Oceanography.bin"},
    {L"航海技术",       L"SailingTechnique.tsv",                  L"SailingTechnique.bin"},
    {L"化学工程",       L"ChemicalEngineering.tsv",               L"ChemicalEngineering.bin"},
    {L"化学",           L"Chemistry.tsv",                         L"Chemistry.bin"},
    {L"机械工程",       L"MechanicalEngineering.tsv",             L"MechanicalEngineering.bin"},
    {L"建筑与园林",     L"ConstructionAndGardening.tsv",          L"ConstructionAndGardening.bin"},
    {L"解剖学",         L"Anatomy.tsv",                           L"Anatomy.bin"},
    {L"昆虫学",         L"Entomology.tsv",                        L"Entomology.bin"},
    {L"力学",           L"Mechanics.tsv",                         L"Mechanics.bin"},
    {L"林业",           L"Forestry.tsv",                          L"Forestry.bin"},
    {L"煤技术",         L"CoalTechnology.tsv",                    L"CoalTechnology.bin"},
    {L"农业",           L"Agriculture.tsv",                       L"Agriculture.bin"},
    {L"胚胎学",         L"Embryology.tsv",                        L"Embryology.bin"},
    {L"生理学",         L"Physiology.tsv",                        L"Physiology.bin"},
    {L"生物物理学",     L"Biophysics.tsv",                        L"Biophysics.bin"},
    {L"石油",           L"Oil.tsv",                               L"Oil.bin"},
    {L"数学",           L"Mathematics.tsv",                       L"Mathematics.bin"},
    {L"水产科学",       L"FisherySciences.tsv",                   L"FisherySciences.bin"},
    {L"天文学",         L"Astronomy.tsv",                         L"Astronomy.bin"},
    {L"铁路技术",       L"RailwayTechnology.tsv",                 L"RailwayTechnology.bin"},
    {L"土壤学",         L"Pedology.tsv",                          L"Pedology.bin"},
    {L"微生物学",       L"Microbiology.tsv",                      L"Microbiology.bin"},
    {L"物理学",         L"Physics.tsv",                           L"Physics.bin"},
    {L"细胞生物学",     L"Biocytology.tsv",                       L"Biocytology.bin"},
    {L"心理学",         L"Psychology.tsv",                        L"Psychology.bin"},
    {L"药学",           L"Pharmacy.tsv",                          L"Pharmacy.bin"},
    {L"冶金",           L"Metallurgy.tsv",                        L"Metallurgy.bin"},
    {L"医学",           L"MedicalScience.tsv",                    L"MedicalScience.bin"},
    {L"遗传学",         L"Genetics.tsv",                          L"Genetics.bin"},
    {L"植物学",         L"Botany.tsv",                            L"Botany.bin"},
    {L"组织学",         L"Histology.tsv",                         L"Histology.bin"},
};

inline constexpr std::size_t kProfessionalDictionaryCount =
    sizeof(kProfessionalDictionaries) / sizeof(kProfessionalDictionaries[0]);
static_assert(kProfessionalDictionaryCount == 49,
              "WhybPinyinDict catalog must contain exactly 49 dictionaries");

inline constexpr std::uint64_t kProfessionalDictionaryAllMask =
    (std::uint64_t{1} << kProfessionalDictionaryCount) - 1;
// Defaults: 游戏 (index 1) + 计算机科学 (index 2).
inline constexpr std::uint64_t kDefaultProfessionalDictionaryMask =
    (std::uint64_t{1} << 1) | (std::uint64_t{1} << 2);

inline std::uint64_t NormalizeProfessionalDictionaryMask(std::uint64_t mask) {
    return mask & kProfessionalDictionaryAllMask;
}

inline bool IsProfessionalDictionaryEnabled(std::uint64_t mask, std::size_t index) {
    return index < kProfessionalDictionaryCount &&
           (NormalizeProfessionalDictionaryMask(mask) &
            (std::uint64_t{1} << index)) != 0;
}