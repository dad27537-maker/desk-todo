// SPDX-License-Identifier: GPL-3.0-only
// Adapted from DeskBox, copyright 2026 Tianyu Zhu. See third_party/DeskBox.
#pragma once
#include "Models/Fence.h"

namespace DesktopOrganization {
inline constexpr const wchar_t* Categories[] = {
    L"文件夹", L"文档", L"图片", L"压缩包", L"快捷方式", L"其他文件", L"设计文件", L"影音"
};
inline constexpr const wchar_t* Subtypes[] = {
    L"PDF", L"文字处理", L"电子表格", L"演示文稿", L"纯文本", L"音频", L"视频"
};

struct Classification {
    std::wstring category;
    std::wstring subtype;
};
Classification Classify(const DesktopItem& item);
bool Eligible(const DesktopItem& item);
std::wstring Route(const DesktopItem& item, const Classification& kind, const std::vector<Fence>& fences);
bool ParseExtensions(const std::wstring& input, std::vector<std::wstring>& output);
RECT NextBounds(RECT work, const std::vector<Fence>& fences);
}
