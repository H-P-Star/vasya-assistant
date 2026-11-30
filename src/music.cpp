#include "music.h"

#include <windows.h>
#include <string>
#include <string_view>

#include <uiautomationclient.h>
#include <wrl/client.h>
#include <shellapi.h>

#include <chrono>
#include <vector>

namespace vasya {
namespace {
using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

struct WindowSearch {
    const std::wstring& path;
    HWND window = nullptr;
    long long largestArea = 0;
};

BOOL CALLBACK FindMusicWindow(HWND window, LPARAM parameter) {
    if (!IsWindowVisible(window) || GetWindow(window, GW_OWNER)) {
        return TRUE;
    }

    auto& search = *reinterpret_cast<WindowSearch*>(parameter);
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) {
        return TRUE;
    }
    wchar_t image[32768];
    DWORD length = ARRAYSIZE(image);
    const bool matches = QueryFullProcessImageNameW(process, 0, image, &length)
        && CompareStringOrdinal(image, static_cast<int>(length), search.path.c_str(),
                                static_cast<int>(search.path.size()), TRUE) == CSTR_EQUAL;
    CloseHandle(process);
    if (!matches) {
        return TRUE;
    }

    WINDOWPLACEMENT position{};
    position.length = sizeof(position);
    if (GetWindowPlacement(window, &position)) {
        const RECT rect = position.rcNormalPosition;
        const auto area = static_cast<long long>(rect.right - rect.left) * (rect.bottom - rect.top);
        if (area > search.largestArea) {
            search.window = window;
            search.largestArea = area;
        }
    }
    return TRUE;
}

HWND MusicWindow(const std::wstring& path) {
    WindowSearch search{path};
    EnumWindows(FindMusicWindow, reinterpret_cast<LPARAM>(&search));
    return search.window;
}

template<typename Interface>
ComPtr<Interface> Pattern(IUIAutomationElement* element, PATTERNID id) {
    ComPtr<Interface> pattern;
    element->GetCurrentPatternAs(id, __uuidof(Interface),
                                 reinterpret_cast<void**>(pattern.GetAddressOf()));
    return pattern;
}

bool Invoke(IUIAutomationElement* element) {
    if (auto action = Pattern<IUIAutomationInvokePattern>(element, UIA_InvokePatternId)) {
        return SUCCEEDED(action->Invoke());
    }
    if (auto action = Pattern<IUIAutomationLegacyIAccessiblePattern>(
            element, UIA_LegacyIAccessiblePatternId)) {
        return SUCCEEDED(action->DoDefaultAction());
    }
    return false;
}

bool SelectTab(IUIAutomationElement* element) {
    if (auto selection = Pattern<IUIAutomationSelectionItemPattern>(
            element, UIA_SelectionItemPatternId)) {
        return SUCCEEDED(selection->Select());
    }
    return Invoke(element);
}

std::wstring StringProperty(IUIAutomationElement* element, PROPERTYID property, bool cached = true) {
    VARIANT value{};
    std::wstring result;
    if (SUCCEEDED(cached ? element->GetCachedPropertyValue(property, &value)
                         : element->GetCurrentPropertyValue(property, &value))
        && value.vt == VT_BSTR && value.bstrVal) {
        result.assign(value.bstrVal, SysStringLen(value.bstrVal));
    }
    VariantClear(&value);
    return result;
}

std::wstring Lower(std::wstring value) {
    if (!value.empty()) {
        CharLowerBuffW(value.data(), static_cast<DWORD>(value.size()));
    }
    return value;
}

bool Contains(std::wstring_view value, std::wstring_view part) {
    return value.find(part) != value.npos;
}

bool SearchFieldName(std::wstring_view label) {
    return label == L"поиск" || label == L"search" || label == L"поиск по музыке"
        || label == L"поиск по яндекс музыке"
        || (Contains(label, L"трек") && Contains(label, L"исполнител"))
        || (Contains(label, L"track") && Contains(label, L"artist"));
}

bool PlayLabel(std::wstring_view label) {
    return label == L"play" || label == L"playback" || label == L"play button"
        || label == L"воспроизведение" || label == L"слушать" || label == L"играть"
        || label == L"включить" || label == L"кнопка воспроизведения"
        || label == L"воспроизвести" || label.starts_with(L"play track")
        || label.starts_with(L"воспроизвести трек")
        || label.starts_with(L"включить трек") || label.starts_with(L"слушать трек");
}

bool PauseLabel(std::wstring_view label) {
    return label == L"pause" || label == L"пауза" || label == L"кнопка паузы"
        || label.starts_with(L"приостановить") || label.starts_with(L"кнопка воспроизведения, пауза");
}

struct Node {
    ComPtr<IUIAutomationElement> element;
    int parent = -1;
    int end = 0;
    CONTROLTYPEID type = 0;
    bool visible = false;
    bool enabled = false;
    std::wstring name;
    std::wstring role;
    std::wstring css;
    std::wstring value;
    std::wstring legacyValue;
};
using Tree = std::vector<Node>;

void AppendTree(Tree& tree, ComPtr<IUIAutomationElement> element, int parent, int depth) {
    const auto index = static_cast<int>(tree.size());
    Node node;
    node.element = element;
    node.parent = parent;
    element->get_CachedControlType(&node.type);
    BOOL offscreen = TRUE;
    BOOL enabled = FALSE;
    element->get_CachedIsOffscreen(&offscreen);
    element->get_CachedIsEnabled(&enabled);
    node.visible = !offscreen;
    node.enabled = enabled != FALSE;
    node.name = Lower(StringProperty(element.Get(), UIA_NamePropertyId));
    node.role = StringProperty(element.Get(), UIA_AriaRolePropertyId);
    node.css = Lower(StringProperty(element.Get(), UIA_ClassNamePropertyId));
    if (node.type == UIA_EditControlTypeId || node.type == UIA_HyperlinkControlTypeId
        || node.role == L"searchbox") {
        node.value = StringProperty(element.Get(), UIA_ValueValuePropertyId);
        node.legacyValue = StringProperty(element.Get(), UIA_LegacyIAccessibleValuePropertyId);
    }
    tree.push_back(std::move(node));

    ComPtr<IUIAutomationElementArray> children;
    if (depth < 60 && SUCCEEDED(element->GetCachedChildren(&children)) && children) {
        int count = 0;
        children->get_Length(&count);
        for (int i = 0; i < count; ++i) {
            ComPtr<IUIAutomationElement> child;
            if (SUCCEEDED(children->GetElement(i, &child)) && child) {
                AppendTree(tree, std::move(child), index, depth + 1);
            }
        }
    }
    tree[index].end = static_cast<int>(tree.size());
}

Tree Snapshot(IUIAutomationElement* window, IUIAutomationCacheRequest* cache) {
    Tree tree;
    ComPtr<IUIAutomationElement> snapshot;
    if (SUCCEEDED(window->BuildUpdatedCache(cache, &snapshot)) && snapshot) {
        AppendTree(tree, std::move(snapshot), -1, 0);
    }
    return tree;
}

bool IsEdit(const Node& node) {
    return node.enabled && (node.type == UIA_EditControlTypeId || node.role == L"searchbox");
}

bool IsClearSearch(const Node& node) {
    return node.type == UIA_ButtonControlTypeId && node.enabled
        && (node.name == L"очистить поиск" || node.name == L"clear search");
}

int SearchBox(const Tree& tree, IUIAutomation* automation, IUIAutomationElement* previousField,
              bool openedSearch) {
    for (int index = 0; index < static_cast<int>(tree.size()); ++index) {
        const auto& node = tree[index];
        if (IsEdit(node)
            && (node.role == L"searchbox" || SearchFieldName(node.name)
                || Contains(node.css, L"searchinput") || Contains(node.css, L"searchform"))) {
            return index;
        }
    }

    int onlyEdit = -1;
    bool multipleEdits = false;
    bool clearSearch = false;
    for (int index = 0; index < static_cast<int>(tree.size()); ++index) {
        const auto& node = tree[index];
        clearSearch = clearSearch || IsClearSearch(node);
        if (!IsEdit(node)) {
            continue;
        }
        BOOL same = FALSE;
        if (previousField
            && SUCCEEDED(automation->CompareElements(node.element.Get(), previousField, &same)) && same) {
            return index;
        }
        multipleEdits = onlyEdit >= 0;
        onlyEdit = index;
    }
    return (openedSearch || clearSearch) && !multipleEdits ? onlyEdit : -1;
}

IUIAutomationElement* SearchLink(const Tree& tree) {
    for (const auto& node : tree) {
        if (node.visible && node.enabled && (node.name == L"поиск" || node.name == L"search")
            && (node.type == UIA_HyperlinkControlTypeId || node.type == UIA_ButtonControlTypeId
                || node.type == UIA_TabItemControlTypeId)) {
            return node.element.Get();
        }
    }
    return nullptr;
}

int SearchRegion(const Tree& tree, int field) {
    int document = 0;
    for (int index = field; index >= 0; index = tree[index].parent) {
        if (tree[index].role == L"main" || tree[index].name == L"основная часть"
            || tree[index].name == L"main content") {
            return index;
        }
        if (tree[index].type == UIA_DocumentControlTypeId) {
            document = index;
        }
    }
    return document;
}

bool IsTracksTab(const Node& node) {
    return node.visible && node.enabled
        && (node.name == L"треки" || node.name == L"tracks" || node.name == L"песни" || node.name == L"songs")
        && (node.type == UIA_TabItemControlTypeId || node.type == UIA_RadioButtonControlTypeId
            || node.type == UIA_ButtonControlTypeId || node.type == UIA_HyperlinkControlTypeId);
}

bool IsResultTab(const Node& node) {
    return IsTracksTab(node) || (node.visible && (node.type == UIA_TabItemControlTypeId
                                || node.type == UIA_RadioButtonControlTypeId)
        && (node.name == L"топ" || node.name == L"top" || node.name == L"все" || node.name == L"all"));
}

bool NoResults(const Node& node) {
    return node.visible && (node.name.starts_with(L"ничего не найдено") || node.name == L"нет результатов"
        || node.name == L"nothing found" || node.name == L"no results found"
        || node.name.starts_with(L"по вашему запросу ничего не найдено")
        || node.name.starts_with(L"по вашему запросу ничего не нашлось"));
}

bool IsTrack(const Node& node) {
    return (node.type == UIA_HyperlinkControlTypeId
            && (Contains(node.value, L"/track/") || Contains(node.legacyValue, L"/track/")
                || node.name.starts_with(L"трек ") || node.name.starts_with(L"track ")))
        || (node.type == UIA_ImageControlTypeId
            && (node.name.starts_with(L"трек ") || node.name.starts_with(L"track ")))
        || Contains(node.css, L"commontrack") || Contains(node.css, L"track_root")
        || Contains(node.css, L"trackrow")
        || Contains(node.css, L"trackitem");
}

bool IsPlayer(const Node& node) {
    return node.role == L"contentinfo" || node.role == L"footer"
        || Contains(node.css, L"playerbar") || Contains(node.css, L"playercontrols")
        || node.name == L"плеер" || node.name == L"player";
}

bool PlayerControls(const Tree& tree, int index, int region) {
    for (; index > region; index = tree[index].parent) {
        if (IsPlayer(tree[index])) {
            return true;
        }
    }
    return false;
}

struct TrackMatch {
    std::wstring title;
    std::wstring artist;
};

bool Named(std::wstring_view label, std::wstring_view name, std::wstring_view ru,
           std::wstring_view en) {
    if (label.starts_with(ru)) {
        label.remove_prefix(ru.size());
    } else if (label.starts_with(en)) {
        label.remove_prefix(en.size());
    }
    return SearchKey(label) == name;
}

bool IsArtist(const Node& node) {
    return node.type == UIA_HyperlinkControlTypeId
        && (Contains(node.value, L"/artist/") || Contains(node.legacyValue, L"/artist/")
            || Contains(node.css, L"artist") || node.name.starts_with(L"артист ")
            || node.name.starts_with(L"исполнитель ") || node.name.starts_with(L"artist "));
}

bool InTrackRow(const Tree& tree, int button, int region, int tabsEnd, const TrackMatch* match) {
    for (int parent = tree[button].parent; parent > region && parent >= tabsEnd; parent = tree[parent].parent) {
        const auto& row = tree[parent];
        if (row.end - parent > 60) {
            break;
        }
        int controls = 0;
        bool track = false;
        bool title = !match;
        bool artist = !match || match->artist.empty();
        for (int index = parent; index < row.end; ++index) {
            const auto& node = tree[index];
            track = track || IsTrack(node);
            if (match && !title && IsTrack(node)) {
                title = Named(node.name, match->title, L"трек ", L"track ");
            }
            if (match && !artist && IsArtist(node)) {
                artist = Named(node.name, match->artist, L"артист ", L"artist ")
                    || Named(node.name, match->artist, L"исполнитель ", L"artist ");
            }
            if (node.type == UIA_ButtonControlTypeId && (PlayLabel(node.name) || PauseLabel(node.name))) {
                ++controls;
            }
        }
        if (controls > 1) {
            break;
        }
        if (track && title && artist) {
            return true;
        }
        // A recognized row owns its metadata. Do not borrow an artist from a neighboring card.
        if (Contains(row.css, L"track_root") || Contains(row.css, L"trackrow")
            || Contains(row.css, L"horizontalcardcontainer_root")) {
            break;
        }
    }
    return false;
}

int TrackButton(const Tree& tree, int region, int tabsEnd, const TrackMatch* match) {
    for (int index = tabsEnd; index < tree[region].end; ++index) {
        const auto& node = tree[index];
        if (node.type == UIA_ButtonControlTypeId && node.enabled
            && (PlayLabel(node.name) || PauseLabel(node.name))
            && !PlayerControls(tree, index, region)
            && ((!match && (node.name.starts_with(L"play track")
                            || node.name.starts_with(L"воспроизвести трек")))
                || InTrackRow(tree, index, region, tabsEnd, match))) {
            return index;
        }
    }
    return -1;
}

bool SetSearchText(IUIAutomationElement* field, const wchar_t* text) {
    if (auto value = Pattern<IUIAutomationValuePattern>(field, UIA_ValuePatternId)) {
        if (BSTR buffer = SysAllocString(text)) {
            const HRESULT result = value->SetValue(buffer);
            SysFreeString(buffer);
            if (SUCCEEDED(result)) {
                return true;
            }
        }
    }
    if (auto legacy = Pattern<IUIAutomationLegacyIAccessiblePattern>(
            field, UIA_LegacyIAccessiblePatternId)) {
        return SUCCEEDED(legacy->SetValue(text));
    }
    return false;
}

std::wstring_view FieldValue(const Node& field) {
    return field.value.empty() ? field.legacyValue : field.value;
}

struct SearchResults {
    int start = -1;
    int tracksTab = -1;
    bool empty = false;
};

SearchResults InspectResults(const Tree& tree, int field, int region) {
    SearchResults results;
    for (int index = field + 1; index < tree[region].end; ++index) {
        const auto& node = tree[index];
        if (IsResultTab(node)) {
            results.start = node.end;
            if (results.tracksTab < 0 && IsTracksTab(node)) {
                results.tracksTab = index;
            }
        } else if (results.start < 0 && (node.name == L"лучшие результаты"
                   || node.name == L"best results" || node.name == L"top results")) {
            results.start = index + 1;
        }
        results.empty = results.empty || NoResults(node);
    }
    return results;
}

ComPtr<IUIAutomationCacheRequest> CreateCache(IUIAutomation* automation) {
    ComPtr<IUIAutomationCacheRequest> cache;
    ComPtr<IUIAutomationCondition> raw;
    if (FAILED(automation->CreateCacheRequest(&cache))
        || FAILED(automation->get_RawViewCondition(&raw))
        || FAILED(cache->put_TreeFilter(raw.Get()))
        || FAILED(cache->put_TreeScope(static_cast<TreeScope>(TreeScope_Element | TreeScope_Descendants)))) {
        return {};
    }
    for (PROPERTYID property : {UIA_ControlTypePropertyId, UIA_IsOffscreenPropertyId,
                                UIA_IsEnabledPropertyId, UIA_NamePropertyId,
                                UIA_AriaRolePropertyId, UIA_ClassNamePropertyId,
                                UIA_ValueValuePropertyId, UIA_LegacyIAccessibleValuePropertyId}) {
        if (FAILED(cache->AddProperty(property))) {
            return {};
        }
    }
    return cache;
}

bool CurrentPause(IUIAutomationElement* button) {
    return PauseLabel(Lower(StringProperty(button, UIA_NamePropertyId, false)));
}

bool PlaybackInPlayer(const Tree& tree, const TrackMatch& match) {
    for (int root = 0, count = static_cast<int>(tree.size()); root < count; ++root) {
        if (!IsPlayer(tree[root])) {
            continue;
        }
        bool playing = false;
        bool title = false;
        bool artist = match.artist.empty();
        for (int index = root + 1; index < tree[root].end; ++index) {
            const auto& node = tree[index];
            playing = playing || (node.type == UIA_ButtonControlTypeId && PauseLabel(node.name));
            title = title || (IsTrack(node) && Named(node.name, match.title, L"трек ", L"track "));
            artist = artist || (IsArtist(node) && (Named(node.name, match.artist, L"артист ", L"artist ")
                || Named(node.name, match.artist, L"исполнитель ", L"artist ")));
        }
        if (playing && title && artist) {
            return true;
        }
    }
    return false;
}

bool PlaybackInResults(const Tree& tree, int region, int start, const TrackMatch& match) {
    for (int index = start; index < tree[region].end; ++index) {
        const auto& node = tree[index];
        if (node.type == UIA_ButtonControlTypeId && PauseLabel(node.name)
            && !PlayerControls(tree, index, region)
            && InTrackRow(tree, index, region, start, &match)) {
            return true;
        }
    }
    return false;
}

Playback Confirm(HWND window, IUIAutomationElement* root, IUIAutomationCacheRequest* cache,
                 const Tree& tree, int button, const TrackMatch& match, std::stop_token stop) {
    auto* element = tree[button].element.Get();
    if (stop.stop_requested()) {
        return Playback::Cancelled;
    }
    if (PauseLabel(tree[button].name)) {
        return Playback::Playing;
    }
    if (!Invoke(element)) {
        return Playback::NotConfirmed;
    }

    const auto deadline = Clock::now() + 4s;
    do {
        if (stop.stop_requested()) {
            return Playback::Cancelled;
        }
        if (!IsWindow(window)) {
            return Playback::NotConfirmed;
        }
        if (CurrentPause(element)) {
            return Playback::Playing;
        }
        // Navigation and React re-rendering can replace the original button.
        const auto snapshot = Snapshot(root, cache);
        if (PlaybackInPlayer(snapshot, match)) {
            return Playback::Playing;
        }
        for (int index = 0, count = static_cast<int>(snapshot.size()); index < count; ++index) {
            if (!IsEdit(snapshot[index])) {
                continue;
            }
            const int region = SearchRegion(snapshot, index);
            const auto results = InspectResults(snapshot, index, region);
            if (results.start >= 0 && PlaybackInResults(snapshot, region, results.start, match)) {
                return Playback::Playing;
            }
        }
        Sleep(150);
    } while (Clock::now() < deadline);
    return Playback::NotConfirmed;
}

struct Apartment {
    const HRESULT result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ~Apartment() {
        if (SUCCEEDED(result)) {
            CoUninitialize();
        }
    }
};
}

Playback Play(const std::filesystem::path& player, const Track& track, std::stop_token stop,
              const std::function<void(std::wstring_view)>& status) {
    if (stop.stop_requested()) {
        return Playback::Cancelled;
    }
    std::error_code error;
    if (!std::filesystem::is_regular_file(player, error)) {
        return Playback::AppMissing;
    }
    const std::wstring path = player.native();
    const std::wstring query = track.query();
    const TrackMatch match{SearchKey(track.title), SearchKey(track.artist)};
    if (match.title.empty() || (!track.artist.empty() && match.artist.empty())) {
        return Playback::NoExactMatch;
    }

    status(L"Открываю Яндекс Музыку…");
    HWND window = MusicWindow(path);
    if (!window) {
        const auto launched = ShellExecuteW(nullptr, L"open", path.c_str(),
                                           L"--force-renderer-accessibility", nullptr, SW_SHOWNOACTIVATE);
        if (reinterpret_cast<INT_PTR>(launched) <= 32) {
            return Playback::WindowUnavailable;
        }
        const auto deadline = Clock::now() + 15s;
        while (!window && !stop.stop_requested() && Clock::now() < deadline) {
            Sleep(90);
            window = MusicWindow(path);
        }
        if (!window || stop.stop_requested()) {
            return stop.stop_requested() ? Playback::Cancelled : Playback::WindowUnavailable;
        }
    }
    if (IsIconic(window)) {
        ShowWindowAsync(window, SW_SHOWNOACTIVATE);
    }

    Apartment apartment;
    ComPtr<IUIAutomation> automation;
    if (FAILED(apartment.result)
        || FAILED(CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER,
                                   IID_PPV_ARGS(automation.GetAddressOf())))) {
        return Playback::SearchUnavailable;
    }
    ComPtr<IUIAutomation2> timeouts;
    if (SUCCEEDED(automation.As(&timeouts))) {
        timeouts->put_ConnectionTimeout(2000);
        timeouts->put_TransactionTimeout(2000);
    }
    const auto cache = CreateCache(automation.Get());
    ComPtr<IUIAutomationElement> root;
    if (!cache || FAILED(automation->ElementFromHandle(window, &root)) || !root) {
        return Playback::SearchUnavailable;
    }

    enum class Phase { Locate, Clear, Submit, Results };
    Phase phase = Phase::Locate;
    ComPtr<IUIAutomationElement> knownField;
    auto navigationRetry = Clock::time_point{};
    auto filtersReady = Clock::time_point{};
    bool openedTracks = false;
    auto deadline = Clock::now() + 7s;

    while (!stop.stop_requested() && Clock::now() < deadline) {
        if (!IsWindow(window)) {
            return Playback::WindowUnavailable;
        }
        const auto tree = Snapshot(root.Get(), cache.Get());
        const int field = SearchBox(tree, automation.Get(), knownField.Get(),
                                    navigationRetry != Clock::time_point{});
        if (field < 0) {
            if (phase == Phase::Locate && Clock::now() >= navigationRetry) {
                if (auto* link = SearchLink(tree); link && Invoke(link)) {
                    navigationRetry = Clock::now() + 1s;
                }
            }
            Sleep(100);
            continue;
        }
        knownField = tree[field].element;
        const auto value = FieldValue(tree[field]);
        const int region = SearchRegion(tree, field);
        const auto results = InspectResults(tree, field, region);

        if (phase == Phase::Locate) {
            if (value == query) {
                phase = Phase::Results;
                deadline = Clock::now() + 9s;
                status(L"Проверяю выдачу Яндекс Музыки…");
            } else {
                if (!value.empty() && !SetSearchText(knownField.Get(), L"")) {
                    return Playback::SearchUnavailable;
                }
                phase = Phase::Clear;
            }
        }
        if (phase == Phase::Clear) {
            // The filters can remain visible after the previous results disappear.
            const bool cleared = value.empty() && !results.empty
                && (results.start < 0 || TrackButton(tree, region, results.start, nullptr) < 0);
            if (cleared) {
                if (stop.stop_requested() || !SetSearchText(knownField.Get(), query.c_str())) {
                    return stop.stop_requested() ? Playback::Cancelled : Playback::SearchUnavailable;
                }
                phase = Phase::Submit;
                deadline = Clock::now() + 9s;
                status(L"Ищу точное совпадение в Яндекс Музыке…");
            }
        } else if (phase == Phase::Submit && value == query) {
            phase = Phase::Results;
        }
        if (phase == Phase::Results) {
            if (value != query) {
                return Playback::SearchUnavailable;
            }
            const int button = results.start >= 0 ? TrackButton(tree, region, results.start, &match) : -1;
            if (button >= 0 && !stop.stop_requested()) {
                status(L"Подтверждаю воспроизведение…");
                return Confirm(window, root.Get(), cache.Get(), tree, button, match, stop);
            }
            if (results.empty) {
                return Playback::NoExactMatch;
            }
            if (results.tracksTab >= 0 && !openedTracks) {
                if (filtersReady == Clock::time_point{}) {
                    filtersReady = Clock::now();
                } else if (Clock::now() - filtersReady >= 400ms) {
                    openedTracks = SelectTab(tree[results.tracksTab].element.Get());
                }
            }
        }
        Sleep(100);
    }
    if (stop.stop_requested()) {
        return Playback::Cancelled;
    }
    return phase == Phase::Results ? Playback::NoExactMatch : Playback::SearchUnavailable;
}
}
