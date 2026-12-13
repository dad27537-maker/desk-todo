// SPDX-License-Identifier: GPL-3.0-only
// Port of DeskBox's classifier, scanner exclusions and rule precedence.
// Copyright 2026 Tianyu Zhu. C++ adaptation, see third_party/DeskBox.
#include "DesktopOrganization.h"
#include "ShellIntegrationService.h"
#include <algorithm>
#include <cwctype>
#include <filesystem>
#include <limits>
#include <regex>
#include <sstream>
#include <string_view>

namespace DesktopOrganization {
namespace {
struct ExtensionGroup {
    const wchar_t* category;
    const wchar_t* subtype;
    std::wstring_view extensions;
};

constexpr ExtensionGroup rules[] = {
    {L"快捷方式", L"", L".lnk .url .appref-ms"},
    {L"设计文件", L"", L".rp .rplib .xmind .mmap .emmx .pos .fig .sketch .xd .psd .psb .ai .eps .cdr .indd .idml .afdesign .afphoto .afpub .dwg .dxf .blend .fbx .obj .stl .3ds .step .stp .iges .igs"},
    {L"图片", L"", L".jpg .jpeg .png .gif .bmp .webp .svg .heic .heif .tif .tiff .raw .avif .jxl .ico .icns .cr2 .cr3 .nef .arw .dng .orf .rw2"},
    {L"影音", L"音频", L".mp3 .wav .flac .aac .m4a .ogg .opus .wma .ape .alac .aiff"},
    {L"影音", L"视频", L".mp4 .mkv .mov .avi .wmv .webm .m4v .flv .ts .mts .m2ts .mpg .mpeg .3gp"},
    {L"压缩包", L"", L".zip .7z .rar .tar .gz .tgz .bz2 .xz .zst .cab .iso .img .exe .msi .msix .appx .appxbundle .msixbundle"},
    {L"文档", L"", L".epub .mobi .azw3 .chm .one"},
    {L"文档", L"文字处理", L".doc .docx .rtf .odt .wps .wpt .pages"},
    {L"文档", L"电子表格", L".xls .xlsx .xlsm .xlsb .csv .tsv .ods .et .ett .numbers"},
    {L"文档", L"PDF", L".pdf .ofd .xps"},
    {L"文档", L"演示文稿", L".ppt .pptx .pptm .odp .dps .dpt .key"},
    {L"文档", L"纯文本", L".txt .md .markdown .log .json .yaml .yml .xml .ini .toml .cfg .conf .sql"},
};

bool ContainsExtension(std::wstring_view values, std::wstring_view extension) {
    if (extension.empty()) return false;
    while (!values.empty()) {
        auto end = values.find(L' ');
        if (values.substr(0, end) == extension) return true;
        if (end == std::wstring_view::npos) break;
        values.remove_prefix(end + 1);
    }
    return false;
}

bool Installer(std::wstring name) {
    std::transform(name.begin(), name.end(), name.begin(), std::towlower);
    for (auto keyword : {L"setup", L"install", L"unins", L"update", L"upgrade", L"patch", L"hotfix",
                         L"driver", L"redist", L"runtime", L"bootstrapper", L"安装", L"升级", L"更新",
                         L"驱动", L"补丁", L"卸载"}) {
        if (name.find(keyword) != std::wstring::npos) return true;
    }
    for (auto keyword : {L"portable", L"绿色", L"免安装", L"单文件"}) {
        if (name.find(keyword) != std::wstring::npos) return false;
    }
    static const std::wregex version(LR"((^|[\s._-])v?\d+\.\d+([\s._-]|\d|$))");
    return std::regex_search(name, version);
}
}

Classification Classify(const DesktopItem& item) {
    if (item.isDirectory) return {L"文件夹", {}};
    if (item.ext == L".exe") {
        return {Installer(std::filesystem::path(item.name).stem().wstring()) ? L"压缩包" : L"快捷方式", {}};
    }
    for (const auto& rule : rules) {
        if (ContainsExtension(rule.extensions, item.ext)) return {rule.category, rule.subtype};
    }
    return {L"其他文件", {}};
}

bool Eligible(const DesktopItem& item) {
    if (item.name.rfind(L"~$", 0) == 0 || _wcsicmp(item.name.c_str(), L"desktop.ini") == 0 ||
        ContainsExtension(L".tmp .temp .part .partial .crdownload .download .opdownload .aria2 .!ut .bc!", item.ext))
        return false;
    const DWORD attributes = GetFileAttributesW(item.fullPath.c_str());
    constexpr DWORD skip = FILE_ATTRIBUTE_TEMPORARY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM |
        FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS;
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & skip)) return false;
    if (attributes & FILE_ATTRIBUTE_REPARSE_POINT) {
        WIN32_FIND_DATAW entry{};
        HANDLE find = FindFirstFileW(item.fullPath.c_str(), &entry);
        if (find == INVALID_HANDLE_VALUE) return false;
        FindClose(find);
        // Only locally hydrated Cloud Files tags are eligible. Avoid following
        // junctions and symlinks that could resolve outside the desktop.
        if ((entry.dwReserved0 & ~0x0000F000u) != IO_REPARSE_TAG_CLOUD) return false;
    }
    return !ShellIntegrationService::IsProtectedDesktopItem(item.fullPath);
}

std::wstring Route(const DesktopItem& item, const Classification& kind, const std::vector<Fence>& fences) {
    int best = 0;
    std::wstring target;
    for (const auto& fence : fences) {
        if (fence.kind != FenceKind::Standard || fence.isMappedFolder) continue;
        int rank = 0;
        if (!item.isDirectory && std::find(fence.organizeExtensions.begin(),
                fence.organizeExtensions.end(), item.ext) != fence.organizeExtensions.end()) rank = 3;
        else if (!kind.subtype.empty() && fence.organizeCategory == kind.subtype) rank = 2;
        else if (fence.organizeCategory == kind.category) rank = 1;
        if (rank > best || (rank && rank == best && fence.id < target)) {
            best = rank;
            target = fence.id;
        }
    }
    return target;
}

// DesktopOrganizationPlacementPlanner scans each column from the top,
// starting at the right edge. Existing fences keep their current bounds.
RECT NextBounds(RECT work, const std::vector<Fence>& fences) {
    constexpr LONG width = 360, height = 240, gap = 12, margin = 16;
    const LONG padX = work.right - work.left >= width + 2 * margin ? margin : 0;
    const LONG padY = work.bottom - work.top >= height + 2 * margin ? margin : 0;
    const LONG left = work.left + padX, top = work.top + padY;
    const LONG right = (std::max)(left, work.right - padX - width);
    const LONG bottom = (std::max)(top, work.bottom - padY - height);
    RECT best{};
    long long bestArea = (std::numeric_limits<long long>::max)();
    LONG bestDistance = 0;
    for (LONG x = right; x >= left; x -= width + gap) {
        for (LONG y = top; y <= bottom; y += height + gap) {
            const RECT candidate{x, y, x + width, y + height};
            long long area = 0;
            for (const auto& fence : fences) {
                RECT overlap{};
                if (fence.monitorOnline && IntersectRect(&overlap, &candidate, &fence.rect))
                    area += (overlap.right - overlap.left) * (overlap.bottom - overlap.top);
            }
            if (!area) return candidate;
            const LONG distance = right - x + y - top;
            if (area < bestArea || (area == bestArea && distance < bestDistance)) {
                best = candidate;
                bestArea = area;
                bestDistance = distance;
            }
        }
    }
    return best;
}

bool ParseExtensions(const std::wstring& input, std::vector<std::wstring>& output) {
    std::wstring normalized = input;
    for (auto& ch : normalized) {
        if (ch == L',' || ch == L'，' || ch == L';' || ch == L'；') ch = L' ';
        else ch = std::towlower(ch);
    }
    std::wistringstream tokens(normalized);
    std::vector<std::wstring> result;
    for (std::wstring token; tokens >> token;) {
        if (token.front() != L'.') token.insert(token.begin(), L'.');
        if (token.size() < 2 || token.size() > 64 || token.find_first_of(L".*?<>:|/\\\"", 1) != std::wstring::npos)
            return false;
        if (std::find(result.begin(), result.end(), token) == result.end()) result.push_back(token);
    }
    output = std::move(result);
    return true;
}
}
