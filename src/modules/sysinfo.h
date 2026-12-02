// Подробные сведения о системе (окно «Сведения о системе», вкладка «1 Старт») — как в программах инвентаризации:
// сводка, ОС (в том числе офлайн-Windows), процессор, плата и BIOS, память, видео, мониторы (EDID), диски и тома,
// сеть, батарея и основные датчики температуры (диски — SMART/NVMe, термозона ACPI — процессор/плата).
// Только чтение; без WMI и PowerShell, работает в WinPE. Экспорт в HTML и текст.
#pragma once
#include "../win/app.h"

namespace wr {

// Разделы по порядку; строки — «параметр / значение». Заголовки разделов — русские (переводятся на выходе).
std::vector<Section> SysInfoCollect(const Target& t);
Section SysInfoSensors();                                  // только датчики (быстрое обновление)
std::string SysInfoText(const std::vector<Section>& s);    // для буфера обмена и .txt
std::string SysInfoHtml(const std::vector<Section>& s, const std::string& subtitle);

}  // namespace wr
