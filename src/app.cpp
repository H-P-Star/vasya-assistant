#include "music.h"
#include "resource.h"
#include "voice.h"

#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <mmsystem.h>
#include <shellapi.h>

#include <filesystem>
#include <mutex>
#include <thread>
#include <utility>

namespace {
constexpr wchar_t settingsKey[] = L"Software\\VasyaNext";
constexpr wchar_t playerKey[] = L"YandexMusicPath";
constexpr wchar_t microphoneKey[] = L"Microphone";
constexpr wchar_t initialStatus[] = L"Нажмите «Слушать» и скажите: «Включи трек Перемен исполнителя Кино».";
constexpr UINT trayMessage = WM_APP + 1;
constexpr int hotkeyId = 1;
constexpr UINT trayOpen = 1;
constexpr UINT trayExit = 2;

std::wstring Setting(const wchar_t* name) {
    std::wstring value(32768, L'\0');
    DWORD size = static_cast<DWORD>(value.size() * sizeof(wchar_t));
    if (RegGetValueW(HKEY_CURRENT_USER, settingsKey, name, RRF_RT_REG_SZ, nullptr, value.data(), &size)
        != ERROR_SUCCESS) {
        return {};
    }
    value.resize(wcslen(value.c_str()));
    return value;
}

bool Store(const wchar_t* name, const std::wstring& value) {
    const auto size = static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t));
    return RegSetKeyValueW(HKEY_CURRENT_USER, settingsKey, name, REG_SZ, value.c_str(), size) == ERROR_SUCCESS;
}

std::filesystem::path DefaultPlayer() {
    constexpr auto pattern = L"%LOCALAPPDATA%\\Programs\\YandexMusic\\Яндекс Музыка.exe";
    const auto size = ExpandEnvironmentStringsW(pattern, nullptr, 0);
    if (size == 0) {
        return {};
    }
    std::wstring path(size, L'\0');
    const auto written = ExpandEnvironmentStringsW(pattern, path.data(), size);
    if (written == 0 || written > size) {
        return {};
    }
    path.resize(written - 1);
    return path;
}

std::filesystem::path ModelFile() {
    std::wstring module(32768, L'\0');
    const auto count = GetModuleFileNameW(nullptr, module.data(), static_cast<DWORD>(module.size()));
    if (count == 0 || count == module.size()) {
        return {};
    }
    module.resize(count);
    return std::filesystem::path(module).parent_path() / L"models" / L"whisper.bin";
}

std::wstring Edit(HWND window, int id) {
    wchar_t value[241]{};
    GetDlgItemTextW(window, id, value, ARRAYSIZE(value));
    return vasya::Trim(value);
}

const wchar_t* PlaybackStatus(vasya::Playback result) {
    using vasya::Playback;
    switch (result) {
        case Playback::Playing: return L"Воспроизведение подтверждено.";
        case Playback::Cancelled: return L"Команда отменена.";
        case Playback::AppMissing: return L"Не найден EXE Яндекс Музыки. Укажите путь к приложению.";
        case Playback::WindowUnavailable: return L"Не удалось открыть окно Яндекс Музыки.";
        case Playback::SearchUnavailable: return L"Клиент не предоставил доступ к поиску. Проверьте, что вы вошли в аккаунт.";
        case Playback::NoExactMatch: return L"Точного совпадения в доступной выдаче нет. Проверьте название и исполнителя.";
        case Playback::NotConfirmed: return L"Трек найден. Клиент не подтвердил, что воспроизведение началось.";
    }
    return L"Яндекс Музыка ответила неизвестным состоянием.";
}

struct Progress {
    std::wstring status;
    std::wstring transcript;
    std::optional<vasya::Track> parsed;
    bool done = true;
};

class Assistant {
public:
    Assistant() : player(Setting(playerKey)), microphones(vasya::Microphones()) {
        if (player.empty()) {
            player = DefaultPlayer();
        }
        preload_ = std::jthread([this] {
            try {
                voice_.Load(ModelFile());
            } catch (...) {
                // Report the error on an explicit voice request. Manual search can still run.
            }
        });
    }

    bool Busy() const {
        return worker_.joinable();
    }

    void Cancel() {
        worker_.request_stop();
    }

    void Start(std::optional<vasya::Track> submitted, unsigned device) {
        if (Busy()) {
            return;
        }
        {
            std::scoped_lock lock(mutex_);
            progress_ = {submitted ? L"Ищу трек…" : L"Подготавливаю распознавание…", {}, std::nullopt, false};
        }
        worker_ = std::jthread([this, submitted = std::move(submitted), device, path = player](std::stop_token stop) mutable {
            try {
                if (!submitted) {
                    submitted = Listen(device, stop);
                    if (!submitted) {
                        return;
                    }
                }
                const auto outcome = vasya::Play(path, *submitted, stop, [this](std::wstring_view text) {
                    Publish(text);
                });
                Finish(PlaybackStatus(outcome), stop);
            } catch (...) {
                Finish(L"Ошибка обработки команды. Проверьте настройки и повторите попытку.", stop);
            }
        });
    }

    Progress Snapshot() {
        Progress report;
        {
            std::scoped_lock lock(mutex_);
            report = progress_;
        }
        if (report.done && worker_.joinable()) {
            worker_.join();
        }
        return report;
    }

    std::filesystem::path player;
    const std::vector<vasya::Microphone> microphones;

private:
    void Publish(std::wstring_view status) {
        std::scoped_lock lock(mutex_);
        progress_.status = status;
    }

    void Finish(std::wstring_view status, std::stop_token stop) {
        std::scoped_lock lock(mutex_);
        progress_.status = stop.stop_requested() ? L"Команда отменена." : status;
        progress_.done = true;
    }

    std::optional<vasya::Track> Listen(unsigned device, std::stop_token stop) {
        const auto model = ModelFile();
        std::error_code unavailable;
        if (!std::filesystem::is_regular_file(model, unavailable)) {
            Finish(L"Не удалось открыть модель. Запустите Вася из установленной или полностью распакованной папки.", stop);
            return std::nullopt;
        }
        if (stop.stop_requested()) {
            Finish(L"", stop);
            return std::nullopt;
        }
        Publish(L"Слушаю…");
        Beep(880, 70);
        std::vector<int16_t> audio;
        try {
            audio = vasya::Record(device, stop);
        } catch (...) {
            Finish(L"Микрофон недоступен. Проверьте устройство и разрешение Windows на запись.", stop);
            return std::nullopt;
        }
        if (audio.empty()) {
            Finish(L"Не удалось записать законченную фразу. Повторите короткой командой.", stop);
            return std::nullopt;
        }
        Publish(L"Распознаю речь…");
        if (preload_.joinable()) {
            preload_.join();
        }
        try {
            voice_.Load(model);
        } catch (...) {
            Finish(L"Не удалось открыть модель Whisper. Переустановите пакет.", stop);
            return std::nullopt;
        }
        const auto transcript = voice_.Decode(audio, stop);
        auto track = vasya::ParseVoice(transcript);
        {
            std::scoped_lock lock(mutex_);
            progress_.transcript = transcript;
            progress_.parsed = track;
        }
        if (!track) {
            Finish(L"Команда не распознана. Скажите «включи трек» или введите название вручную.", stop);
        }
        return track;
    }

    std::mutex mutex_;
    Progress progress_;
    vasya::Voice voice_;
    std::jthread preload_;
    std::jthread worker_;
};

struct DialogState {
    Assistant assistant;
    NOTIFYICONDATAW tray{};
    bool trayAdded = false;
    bool hotkey = false;
    std::wstring appliedTranscript;
};

void PickPlayer(HWND window, Assistant& assistant) {
    wchar_t path[32768]{};
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = window;
    dialog.lpstrFilter = L"Приложения (*.exe)\0*.exe\0";
    dialog.lpstrFile = path;
    dialog.nMaxFile = ARRAYSIZE(path);
    dialog.lpstrTitle = L"Выберите Яндекс Музыка.exe";
    dialog.Flags = OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&dialog)) {
        assistant.player = std::filesystem::path(path);
        const bool saved = Store(playerKey, path);
        SetDlgItemTextW(window, IDC_STATUS, saved ? L"Путь сохранён." : L"Путь установлен до закрытия приложения.");
    }
}

void SetBusy(HWND window, bool busy) {
    for (int control : {IDC_TITLE, IDC_ARTIST, IDC_PLAY, IDC_LISTEN, IDC_MIC, IDC_PLAYER}) {
        EnableWindow(GetDlgItem(window, control), !busy);
    }
    EnableWindow(GetDlgItem(window, IDC_CANCEL), busy);
}

UINT SelectedMicrophone(HWND window) {
    const auto selection = SendDlgItemMessageW(window, IDC_MIC, CB_GETCURSEL, 0, 0);
    if (selection == CB_ERR) {
        return WAVE_MAPPER;
    }
    return static_cast<UINT>(SendDlgItemMessageW(window, IDC_MIC, CB_GETITEMDATA, selection, 0));
}

INT_PTR CALLBACK DialogProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_INITDIALOG) {
        auto& state = *reinterpret_cast<DialogState*>(lParam);
        SetWindowLongPtrW(window, DWLP_USER, lParam);
        SendDlgItemMessageW(window, IDC_TITLE, EM_SETLIMITTEXT, 240, 0);
        SendDlgItemMessageW(window, IDC_ARTIST, EM_SETLIMITTEXT, 240, 0);
        const auto selected = Setting(microphoneKey);
        int initialDevice = 0;
        for (const auto& mic : state.assistant.microphones) {
            const auto index = SendDlgItemMessageW(window, IDC_MIC, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(mic.name.c_str()));
            if (index >= 0) {
                SendDlgItemMessageW(window, IDC_MIC, CB_SETITEMDATA, index, mic.id);
                if (mic.name == selected) {
                    initialDevice = static_cast<int>(index);
                }
            }
        }
        SendDlgItemMessageW(window, IDC_MIC, CB_SETCURSEL, initialDevice, 0);
        state.hotkey = RegisterHotKey(window, hotkeyId, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, VK_SPACE);
        SetDlgItemTextW(window, IDC_STATUS, state.hotkey ? initialStatus : L"Ctrl+Alt+Space занято. Используйте кнопку «Слушать».");
        state.tray.cbSize = sizeof(state.tray);
        state.tray.hWnd = window;
        state.tray.uID = 1;
        state.tray.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
        state.tray.uCallbackMessage = trayMessage;
        state.tray.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
        lstrcpynW(state.tray.szTip, L"Вася", ARRAYSIZE(state.tray.szTip));
        state.trayAdded = Shell_NotifyIconW(NIM_ADD, &state.tray) != FALSE;
        SetBusy(window, false);
        return TRUE;
    }

    auto* state = reinterpret_cast<DialogState*>(GetWindowLongPtrW(window, DWLP_USER));
    if (!state) {
        return FALSE;
    }
    auto& assistant = state->assistant;
    const auto start = [&](std::optional<vasya::Track> track) {
        if (!assistant.Busy()) {
            try {
                assistant.Start(std::move(track), SelectedMicrophone(window));
                SetBusy(window, true);
                SetTimer(window, 1, 70, nullptr);
            } catch (...) {
                SetDlgItemTextW(window, IDC_STATUS, L"Не удалось запустить обработку команды.");
            }
        }
    };
    switch (message) {
        case WM_TIMER: {
            const auto progress = assistant.Snapshot();
            SetDlgItemTextW(window, IDC_STATUS, progress.status.c_str());
            if (progress.transcript != state->appliedTranscript) {
                SetDlgItemTextW(window, IDC_HEARD, progress.transcript.c_str());
                state->appliedTranscript = progress.transcript;
            }
            if (progress.done) {
                KillTimer(window, 1);
                SetBusy(window, false);
                if (progress.parsed) {
                    SetDlgItemTextW(window, IDC_TITLE, progress.parsed->title.c_str());
                    SetDlgItemTextW(window, IDC_ARTIST, progress.parsed->artist.c_str());
                }
            }
            return TRUE;
        }
        case WM_HOTKEY:
            if (wParam == hotkeyId) {
                if (assistant.Busy()) {
                    assistant.Cancel();
                } else {
                    start(std::nullopt);
                }
                return TRUE;
            }
            return FALSE;
        case WM_COMMAND:
            switch (LOWORD(wParam)) {
                case IDC_PLAY: {
                    vasya::Track track{Edit(window, IDC_TITLE), Edit(window, IDC_ARTIST)};
                    if (vasya::SearchKey(track.title).empty()) {
                        SetDlgItemTextW(window, IDC_STATUS, L"Введите название трека.");
                    } else {
                        start(std::move(track));
                    }
                    return TRUE;
                }
                case IDC_LISTEN: start(std::nullopt); return TRUE;
                case IDC_CANCEL: assistant.Cancel(); return TRUE;
                case IDC_PLAYER: PickPlayer(window, assistant); return TRUE;
                case IDC_MIC:
                    if (HIWORD(wParam) == CBN_SELCHANGE) {
                        const auto id = SelectedMicrophone(window);
                        for (const auto& mic : assistant.microphones) {
                            if (mic.id == id) {
                                Store(microphoneKey, mic.name);
                                break;
                            }
                        }
                    }
                    return TRUE;
                case IDCANCEL:
                    if (assistant.Busy()) {
                        assistant.Cancel();
                    } else {
                        PostMessageW(window, WM_CLOSE, 0, 0);
                    }
                    return TRUE;
            }
            return FALSE;
        case WM_CLOSE:
            if (state->trayAdded) {
                ShowWindow(window, SW_HIDE);
            } else {
                assistant.Cancel();
                EndDialog(window, 0);
            }
            return TRUE;
        case trayMessage:
            if (lParam == WM_LBUTTONDBLCLK) {
                ShowWindow(window, SW_RESTORE);
                SetForegroundWindow(window);
            } else if (lParam == WM_RBUTTONUP) {
                POINT point{};
                GetCursorPos(&point);
                HMENU menu = CreatePopupMenu();
                if (menu) {
                    AppendMenuW(menu, MF_STRING, trayOpen, L"Открыть");
                    AppendMenuW(menu, MF_STRING, trayExit, L"Выйти");
                    SetForegroundWindow(window);
                    const auto command = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON,
                                                        point.x, point.y, 0, window, nullptr);
                    DestroyMenu(menu);
                    PostMessageW(window, WM_NULL, 0, 0);
                    if (command == trayOpen) {
                        ShowWindow(window, SW_RESTORE);
                    } else if (command == trayExit) {
                        assistant.Cancel();
                        EndDialog(window, 0);
                    }
                }
            }
            return TRUE;
        case WM_DESTROY:
            if (state->hotkey) {
                UnregisterHotKey(window, hotkeyId);
            }
            if (state->trayAdded) {
                Shell_NotifyIconW(NIM_DELETE, &state->tray);
            }
            return TRUE;
    }
    return FALSE;
}
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    if (std::wstring_view(GetCommandLineW()).ends_with(L" --check-model")) {
        try {
            vasya::Voice voice;
            voice.Load(ModelFile());
            voice.Decode(std::vector<int16_t>(vasya::sampleRate), {});
            return 0;
        } catch (...) {
            return 2;
        }
    }
    const HANDLE alreadyRunning = CreateMutexW(nullptr, FALSE, L"Local\\VasyaNext");
    if (!alreadyRunning || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (alreadyRunning) {
            CloseHandle(alreadyRunning);
        }
        MessageBoxW(nullptr, L"Вася уже запущен. Найдите его в области уведомлений.", L"Вася", MB_OK);
        return 1;
    }
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&controls);
    DialogState state;
    const auto result = DialogBoxParamW(instance, MAKEINTRESOURCEW(IDD_MAIN), nullptr, DialogProc,
                                        reinterpret_cast<LPARAM>(&state));
    CloseHandle(alreadyRunning);
    return result == -1 ? 1 : 0;
}
