#include "OrganizationDialog.h"
#include "OrganizationResources.h"
#include <commctrl.h>
#include <filesystem>
#include <uxtheme.h>

namespace OrganizationDialog {
namespace {
struct PreviewState {
    FenceManager& manager;
    std::vector<DesktopOrganizeGroup>& groups;
    std::vector<DesktopOrganizeItem*> rows;
    int selected = 0;
    int unavailable = 0;
    bool loading = true;
};

void UpdateCount(HWND dialog, const PreviewState& state) {
    auto text = L"已选 " + std::to_wstring(state.selected) + L" 项";
    if (state.unavailable) text += L"    屏幕离线，跳过 " + std::to_wstring(state.unavailable) + L" 项";
    SetDlgItemTextW(dialog, IDC_ORGANIZE_SUMMARY, text.c_str());
    EnableWindow(GetDlgItem(dialog, IDOK), state.selected > 0);
}

void FillList(HWND dialog, PreviewState& state) {
    HWND list = GetDlgItem(dialog, IDC_ORGANIZE_FILES);
    SetWindowTheme(list, L"Explorer", nullptr);
    ListView_SetExtendedListViewStyle(list, LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    RECT bounds{};
    GetClientRect(list, &bounds);
    int width = bounds.right - GetSystemMetrics(SM_CXVSCROLL);
    const wchar_t* labels[] = {L"桌面项目", L"类型", L"收纳到"};
    const int widths[] = {50, 18, 32};
    for (int i = 0; i < 3; ++i) {
        LVCOLUMNW column{};
        column.mask = LVCF_TEXT | LVCF_WIDTH;
        column.pszText = const_cast<wchar_t*>(labels[i]);
        column.cx = width * widths[i] / 100;
        ListView_InsertColumn(list, i, &column);
    }
    for (auto& group : state.groups) {
        const auto* target = state.manager.GetFenceById(group.targetId);
        std::wstring destination = target ? target->title : group.category + L"（新建）";
        for (auto& item : group.items) {
            item.selected = false;
            if (target && !target->monitorOnline) {
                ++state.unavailable;
                continue;
            }
            auto name = std::filesystem::path(item.path).filename().wstring();
            LVITEMW row{};
            row.mask = LVIF_TEXT;
            row.iItem = static_cast<int>(state.rows.size());
            row.pszText = name.data();
            int index = ListView_InsertItem(list, &row);
            if (index < 0) continue;
            state.rows.push_back(&item);
            ListView_SetItemText(list, index, 1, group.category.data());
            ListView_SetItemText(list, index, 2, destination.data());
            ListView_SetCheckState(list, index, TRUE);
        }
    }
    state.selected = static_cast<int>(state.rows.size());
    state.loading = false;
    UpdateCount(dialog, state);
}

INT_PTR CALLBACK PreviewProc(HWND dialog, UINT message, WPARAM wp, LPARAM lp) {
    auto* state = reinterpret_cast<PreviewState*>(GetWindowLongPtrW(dialog, DWLP_USER));
    if (message == WM_INITDIALOG) {
        SetWindowLongPtrW(dialog, DWLP_USER, lp);
        FillList(dialog, *reinterpret_cast<PreviewState*>(lp));
        return TRUE;
    }
    if (!state) return FALSE;
    if (message == WM_NOTIFY && !state->loading) {
        auto* change = reinterpret_cast<NMLISTVIEW*>(lp);
        if (change->hdr.idFrom == IDC_ORGANIZE_FILES && change->hdr.code == LVN_ITEMCHANGED &&
            (change->uChanged & LVIF_STATE) &&
            ((change->uOldState ^ change->uNewState) & LVIS_STATEIMAGEMASK)) {
            state->selected += (change->uNewState & LVIS_STATEIMAGEMASK) == INDEXTOSTATEIMAGEMASK(2) ? 1 : -1;
            UpdateCount(dialog, *state);
        }
    }
    if (message != WM_COMMAND) return FALSE;
    HWND list = GetDlgItem(dialog, IDC_ORGANIZE_FILES);
    const int count = static_cast<int>(state->rows.size());
    switch (LOWORD(wp)) {
    case IDC_ORGANIZE_ALL:
    case IDC_ORGANIZE_NONE:
        state->loading = true;
        for (int i = 0; i < count; ++i) {
            ListView_SetCheckState(list, i, LOWORD(wp) == IDC_ORGANIZE_ALL);
        }
        state->selected = LOWORD(wp) == IDC_ORGANIZE_ALL ? count : 0;
        state->loading = false;
        UpdateCount(dialog, *state);
        return TRUE;
    case IDOK:
        for (int i = 0; i < count; ++i)
            state->rows[i]->selected = ListView_GetCheckState(list, i) != FALSE;
        EndDialog(dialog, IDOK);
        return TRUE;
    case IDCANCEL:
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    }
    return FALSE;
}

struct EditState {
    FenceManager& manager;
    std::wstring fenceId;
};

INT_PTR CALLBACK EditProc(HWND dialog, UINT message, WPARAM wp, LPARAM lp) {
    if (message == WM_INITDIALOG) {
        auto& state = *reinterpret_cast<EditState*>(lp);
        SetWindowLongPtrW(dialog, DWLP_USER, lp);
        auto* fence = state.manager.GetFenceById(state.fenceId);
        if (!fence) { EndDialog(dialog, IDCANCEL); return TRUE; }
        std::wstring text;
        for (const auto& ext : fence->organizeExtensions) {
            if (!text.empty()) text += L", ";
            text += ext;
        }
        SetWindowTextW(dialog, (fence->title + L" · 按扩展名收纳").c_str());
        SetDlgItemTextW(dialog, IDC_ORGANIZE_EXTENSIONS, text.c_str());
        return TRUE;
    }
    if (message != WM_COMMAND) return FALSE;
    if (LOWORD(wp) == IDOK) {
        auto& state = *reinterpret_cast<EditState*>(GetWindowLongPtrW(dialog, DWLP_USER));
        HWND edit = GetDlgItem(dialog, IDC_ORGANIZE_EXTENSIONS);
        std::wstring input(GetWindowTextLengthW(edit) + 1, L'\0');
        input.resize(GetWindowTextW(edit, input.data(), static_cast<int>(input.size())));
        if (!state.manager.SetOrganizeExtensions(state.fenceId, input)) {
            MessageBoxW(dialog, L"保存失败，请检查扩展名和配置目录的写入权限。", L"收纳规则", MB_ICONWARNING);
            return TRUE;
        }
    } else if (LOWORD(wp) != IDCANCEL) return FALSE;
    EndDialog(dialog, LOWORD(wp));
    return TRUE;
}
}

bool Preview(HWND owner, FenceManager& manager, std::vector<DesktopOrganizeGroup>& groups) {
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_LISTVIEW_CLASSES};
    InitCommonControlsEx(&controls);
    PreviewState state{manager, groups};
    auto result = DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_ORGANIZE_PREVIEW),
        owner, PreviewProc, reinterpret_cast<LPARAM>(&state));
    if (result == -1) MessageBoxW(owner, L"无法打开收纳预览。", L"桌面收纳", MB_ICONERROR);
    return result == IDOK;
}

void EditExtensions(HWND owner, FenceManager& manager, const std::wstring& fenceId) {
    EditState state{manager, fenceId};
    DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_ORGANIZE_RULE),
        owner, EditProc, reinterpret_cast<LPARAM>(&state));
}
}
