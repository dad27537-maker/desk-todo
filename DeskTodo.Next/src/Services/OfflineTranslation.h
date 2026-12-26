#pragma once
#include <atomic>
#include <string>
#include <vector>
namespace OfflineTranslation {
void PrepareForScreenshot(const std::wstring& source, const std::wstring& target);
bool Translate(const std::vector<std::wstring>& texts, const std::wstring& source, const std::wstring& target,
               std::vector<std::wstring>& translations, std::wstring& error, const std::atomic<bool>& cancelled);
}
