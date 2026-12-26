#include <Windows.h>
#include <objbase.h>
#include <oleacc.h>
#include <UIAutomation.h>
#include <wrl/client.h>
#include <string>
#include <vector>
#include <algorithm>

using Microsoft::WRL::ComPtr;

namespace {
// The helper has no window and only considers tray controls belonging to
// the running shell. No reading process memory, mouse synthesis or hooks.
std::wstring Property(IUIAutomationElement* item, PROPERTYID id, bool cached = false) {
    VARIANT v;
    VariantInit(&v);
    std::wstring value;
    const HRESULT hr = cached ? item->GetCachedPropertyValue(id, &v) : item->GetCurrentPropertyValue(id, &v);
    if (SUCCEEDED(hr) && v.vt == VT_BSTR && v.bstrVal)
        value.assign(v.bstrVal, (std::min)(SysStringLen(v.bstrVal), 256u));
    VariantClear(&v);
    for (auto& ch : value) if (ch < 32) ch = L' ';
    return value;
}

std::wstring Identity(IUIAutomationElement* item, DWORD pid, const std::wstring& label) {
    SAFEARRAY* id = nullptr;
    if (FAILED(item->GetRuntimeId(&id)) || !id) return {};
    LONG first = 0, last = -1;
    unsigned long long hash = pid;
    if (SUCCEEDED(SafeArrayGetLBound(id, 1, &first)) && SUCCEEDED(SafeArrayGetUBound(id, 1, &last))
        && last >= first && last - first < 64) {
        for (LONG i = first; i <= last; i++) {
            int n = 0;
            if (FAILED(SafeArrayGetElement(id, &i, &n))) { last = -1; break; }
            hash = hash * 1099511628211ull ^ static_cast<unsigned>(n);
        }
    } else last = -1;
    SafeArrayDestroy(id);
    if (last < 0) return {};
    for (wchar_t c : label) hash = hash * 1099511628211ull ^ c;
    return std::to_wstring(hash);
}

bool Output(const std::wstring& line) {
    char data[2048];
    int count = WideCharToMultiByte(CP_UTF8, 0, line.data(), static_cast<int>(line.size()),
        data, sizeof(data), nullptr, nullptr);
    DWORD written = 0;
    return count && WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), data, count, &written, nullptr) && written == count;
}

bool Activate(IUIAutomationElement* item, bool context) {
    if (context) {
        ComPtr<IUIAutomationElement3> menu;
        return SUCCEEDED(item->QueryInterface(IID_PPV_ARGS(&menu))) && SUCCEEDED(menu->ShowContextMenu());
    }
    ComPtr<IUIAutomationInvokePattern> invoke;
    if (SUCCEEDED(item->GetCurrentPatternAs(UIA_InvokePatternId, IID_PPV_ARGS(&invoke))) && invoke)
        return SUCCEEDED(invoke->Invoke());
    ComPtr<IUIAutomationLegacyIAccessiblePattern> legacy;
    return SUCCEEDED(item->GetCurrentPatternAs(UIA_LegacyIAccessiblePatternId, IID_PPV_ARGS(&legacy))) &&
        legacy && SUCCEEDED(legacy->DoDefaultAction());
}

int ReadTray(const std::wstring& request, bool context, bool diagnostic) {
    DWORD pid = 0;
    GetWindowThreadProcessId(GetShellWindow(), &pid);
    if (!pid) return 3;
    ComPtr<IUIAutomation> automation;
    if (FAILED(CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&automation)))) return 4;
    ComPtr<IUIAutomationCondition> condition;
    if (FAILED(automation->CreateTrueCondition(&condition))) return 4;
    // Fetch structural data in one UIA call. Only read labels for matching
    // tray controls, never for unrelated taskbar windows.
    ComPtr<IUIAutomationCacheRequest> cache;
    if (FAILED(automation->CreateCacheRequest(&cache)) || !cache ||
        FAILED(cache->AddProperty(UIA_ProcessIdPropertyId)) ||
        FAILED(cache->AddProperty(UIA_ClassNamePropertyId)) ||
        FAILED(cache->AddProperty(UIA_ControlTypePropertyId))) cache.Reset();
    int count = 0;
    std::vector<std::wstring> seen, emitted;
    for (auto cls : { L"Shell_TrayWnd", L"TopLevelWindowForOverflowXamlIsland", L"NotifyIconOverflowWindow" }) {
        HWND area = FindWindowW(cls, nullptr);
        DWORD owner = 0;
        if (!area || !GetWindowThreadProcessId(area, &owner) || owner != pid) continue;
        bool classicArea = wcscmp(cls, L"NotifyIconOverflowWindow") == 0;
        if (HWND tray = FindWindowExW(area, nullptr, L"TrayNotifyWnd", nullptr)) {
            // XAML and classic toolbars expose different accessibility roots.
            if (FindWindowExW(tray, nullptr, L"SysPager", nullptr)) { area = tray; classicArea = true; }
        }
        ComPtr<IUIAutomationElement> root;
        ComPtr<IUIAutomationElementArray> elements;
        if (FAILED(automation->ElementFromHandle(area, &root)) || !root) continue;
        const bool cached = cache && SUCCEEDED(root->FindAllBuildCache(
            TreeScope_Descendants, condition.Get(), cache.Get(), &elements)) && elements;
        if (!cached && (FAILED(root->FindAll(TreeScope_Descendants, condition.Get(),
            elements.ReleaseAndGetAddressOf())) || !elements)) continue;
        int length = 0;
        elements->get_Length(&length);
        if (diagnostic) Output(std::wstring(cls) + L" elements " + std::to_wstring(length) + L"\n");
        for (int i = 0; i < length && i < 1024 && count < 128; ++i) {
            ComPtr<IUIAutomationElement> el;
            int process = 0;
            if (FAILED(elements->GetElement(i, &el)) || !el ||
                FAILED(cached ? el->get_CachedProcessId(&process) : el->get_CurrentProcessId(&process)) ||
                static_cast<DWORD>(process) != pid) continue;
            auto kind = Property(el.Get(), UIA_ClassNamePropertyId, cached);
            CONTROLTYPEID type = 0;
            if (cached) el->get_CachedControlType(&type);
            else el->get_CurrentControlType(&type);
            if (diagnostic && !kind.empty() && std::find(seen.begin(), seen.end(), kind) == seen.end()) {
                seen.push_back(kind);
                Output(kind + L" " + std::to_wstring(type) + L"\n");
            }
            const bool classic = type == UIA_ButtonControlTypeId && classicArea;
            bool more = kind == L"SystemTray.ChevronIconView";
            if (kind == L"SystemTray.NormalButton" || kind == L"SystemTray.AccentButton")
                more = Property(el.Get(), UIA_AutomationIdPropertyId).find(L"Chevron") != std::wstring::npos;
            if (!classic && !more && kind != L"SystemTray.NotifyIconView" &&
                kind != L"SystemTray.NormalButton" && kind != L"SystemTray.AccentButton" &&
                kind != L"SystemTray.OmniButtonCenter" && kind != L"SystemTray.OmniButton" && kind != L"SystemTray.NotificationCenterButton") continue;
            auto name = Property(el.Get(), UIA_NamePropertyId);
            auto key = Identity(el.Get(), pid, name);
            if (key.empty() || name.empty() ||
                std::find(emitted.begin(), emitted.end(), key) != emitted.end()) continue;
            emitted.push_back(key);
            ++count;
            if (diagnostic) continue;
            if (request.empty()) {
                if (!Output(key + L"\t" + (more ? L"1" : L"0") + L"\t" + name + L"\n")) return 5;
            } else if (request == key) {
                return Activate(el.Get(), context) ? 0 : 6;
            }
        }
    }
    if (diagnostic) Output(L"Tray controls " + std::to_wstring(count) + L"\n");
    return request.empty() ? 0 : 7;
}
}

int TrayAccess(const std::wstring& command) {
    if (GetFileType(GetStdHandle(STD_OUTPUT_HANDLE)) != FILE_TYPE_PIPE) return 2;
    const bool context = command.rfind(L"tray-menu-", 0) == 0;
    auto key = context || command.rfind(L"tray-open-", 0) == 0 ? command.substr(10) : L"";
    if (command != L"tray-list" && command != L"tray-check" &&
        (key.empty() || key.size() > 20 || key.find_first_not_of(L"0123456789") != std::wstring::npos)) return 2;
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return 4;
    int result = ReadTray(key, context, command == L"tray-check");
    CoUninitialize();
    return result;
}
