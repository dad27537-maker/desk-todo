#pragma once
#include "Managers/FenceManager.h"

namespace OrganizationDialog {
bool Preview(HWND owner, FenceManager& manager, std::vector<DesktopOrganizeGroup>& groups);
void EditExtensions(HWND owner, FenceManager& manager, const std::wstring& fenceId);
}
