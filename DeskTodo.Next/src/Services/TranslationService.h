#pragma once
#include <Windows.h>
#include <atomic>
#include <functional>
#include <string>
#include <vector>
#include "OcrTypes.h"

namespace TranslationService {
enum class Provider { Google, MyMemory, DeepL, Offline };
struct Language { const wchar_t* code; const wchar_t* name; };
const std::vector<Language>& Languages();
struct Settings {
    Provider provider = Provider::Google;
    std::wstring source = L"auto", target = L"zh-Hans";
    std::wstring deeplKey;
};
struct Region { RECT bounds{}; std::wstring original, translated; float confidence = 1; bool needsReview = false; };
struct Result {
    std::wstring original, translated, source, target;
    std::vector<Region> regions;
    std::vector<std::wstring> warnings;
    long long ocrMs = 0, translationMs = 0;
};
struct Request { Provider provider; std::wstring host, path; std::string body; std::wstring headers; };
struct TextChunk { std::wstring text, separator; };
// Provider preferences contain no text or secrets; DeepL keys are DPAPI encrypted separately.
Settings LoadSettings();
bool SaveSettings(const Settings& settings, std::wstring& error);
bool SaveDeepLKey(const std::wstring& key, std::wstring& error);
using Transport = std::function<bool(const Request&, std::string&, std::wstring&,
                                    const std::atomic<bool>&)>;
using RecognitionCallback = std::function<void(const std::vector<OcrService::TextRegion>&)>;
bool TranslateRegions(const std::vector<OcrService::TextRegion>& regions, const Settings& settings,
    Result& result, std::wstring& error, const std::atomic<bool>& cancelled, const Transport& transport = {});
bool TranslateText(const std::wstring& text, const Settings& settings, Result& result,
                   std::wstring& error, const std::atomic<bool>& cancelled,
                   const Transport& transport = {});
bool TranslateBitmap(HBITMAP bitmap, const Settings& settings, Result& result,
                     std::wstring& error, const std::atomic<bool>& cancelled,
                     const Transport& transport = {}, const RecognitionCallback& onRecognized = {});
std::wstring DetectLanguage(const std::wstring& text);
std::string FormEncode(const std::string& value);
std::vector<TextChunk> SplitText(const std::wstring& text, size_t maximumUtf8Bytes);
bool ParseResponse(Provider provider, const std::string& json, Result& result, std::wstring& error);
}
