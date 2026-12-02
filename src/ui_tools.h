// Service-engineer tool windows: offline registry editor, BCD manager, autoruns/msconfig, repair wizard.
#pragma once
#include "win/app.h"

namespace wr {

struct UiHost { HWND main = nullptr; HFONT font = nullptr, mono = nullptr; int dpi = 96; };
extern UiHost g_ui;

// implemented by main.cpp
Target UiCurrentTarget();
std::vector<Target> UiTargets();
bool UiRunning();
void UiStartJob(const std::string& name, const std::string& title, std::function<void(Ctx&)> fn, const Target* target = nullptr);

// implemented by ui_tools.cpp
void OpenRegistryEditor();
void OpenBcdManager();
void OpenAutoruns();
void OpenInstalledApps();
void OpenOfflineExplorer();
void OpenFixWizard();
void OpenFixWizardWith(const std::vector<int>& ids);   // мастер исправлений с отмеченными пунктами (номера исправлений)
void OpenWinReManager();
void OpenWinPeBuilder();
void OpenStorageAccess();
void OpenBsodReference();   // справочник кодов BSOD (ui_bsod.cpp)
void OpenPasswordTool();    // снятие пароля и разблокировка учётных записей (ui_password.cpp)
void OpenPartitionTool();   // разделы диска (diskpart) (ui_partition.cpp)
void OpenRescueCopy();      // спасение данных: копирование файлов с проверкой (ui_rescue.cpp)
void OpenRescueImage();     // спасение данных: образ диска с картой и продолжением (ui_rescue.cpp)
void OpenImageAttach();     // спасение данных: подключить образ .img как диск только для чтения (ui_rescue.cpp)
void OpenShadowCopies();    // спасение данных: теневые копии (предыдущие версии файлов) (ui_rescue.cpp)
void OpenUndelete();        // спасение данных: поиск удалённых файлов — $MFT (NTFS) и сигнатуры (ui_undelete.cpp)
void OpenUndeleteAs(int how);   // то же, сразу: 1 — по сигнатурам, 2 — потерянные разделы, 3 — файл образа (ui_undelete.cpp)
void OpenRescueGuide();     // спасение данных: мастер «Что случилось с файлами?» (ui_rescue.cpp)
void UiCancelJob();         // остановить текущее фоновое задание, как «Отмена» главного окна (main.cpp)
void OpenSysInfoTool();     // сведения о системе: подробно, датчики, экспорт (ui_sysinfo.cpp)
void OpenAccountsTool();    // учётные записи: администраторы, включение, пароль (ui_accounts.cpp)
void OpenUpdatesTool();     // обновления Windows: просмотр, удаление, пауза (ui_updates.cpp)
void OpenProfilesTool();    // профили пользователей: временный профиль, путь, права, пересоздание (ui_profiles.cpp)
void OpenChangedTool();          // «Изменено WinRepair»: всё, что можно вернуть, в одном окне (ui_changed.cpp)
void UiOpenUndoSession();        // «Отменить изменения сеанса…» главного окна (main.cpp)
void OpenSysRepairTool(int tab);   // ремонт системы: 0 раздел EFI, 1 Пуск и панель задач, 2 печать, 3 проверка памяти (ui_sysrepair.cpp)
void UiRefreshTargets();  // implemented by main.cpp
void UiSelectTarget(const Target& t);             // select the target in the main window (implemented by main.cpp)
void UiRunCatalog(int no);                         // confirm + run a catalogue command (main.cpp)
void UiRunModule(const std::string& actionName);   // run a main-window action by its name (main.cpp)
void OpenTriage();
void OpenTriageWith(int symptom);   // открыть «Что случилось?» с выбранным симптомом и сразу запустить проверку
void OpenPlaybooks();
void UiRunPlaybook(const std::string& id);   // confirm the plan and run (ui_playbooks.cpp)
// thread-safe hooks used by playbook steps (implemented by main.cpp; they marshal to the UI thread)
bool UiConfirm(const std::wstring& text, int level);   // level 0 info, 1 warning, 2 danger
bool UiAsk(const std::wstring& title, const std::wstring& prompt, const std::wstring& def, std::string& out);
void UiOpenWindow(const std::string& name);
void OpenSaveData();
void UiJobDone();   // refresh open windows
// Справка (ui_help.cpp): окно справки, F1 и кнопка «?»; topic — метка раздела ({#метка} в help\help.ru.txt).
void ShowHelp(const std::string& topic = "");
std::string HelpTopicForWindow(HWND w);   // раздел справки для окна инструмента (по классу окна) или ""
void UiShutdown();  // unload hives, unmount temporary volumes

}  // namespace wr
