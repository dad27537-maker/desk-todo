#include "TranslationService.h"
#include "AtomicFile.h"
#include "DesktopPathService.h"
#include "OcrService.h"
#include "OfflineTranslation.h"
#include <wincrypt.h>
#include <mutex>
#include <map>
#include <deque>
#include <future>
#include <regex>
#include <winhttp.h>
#include <elscore.h>
#include <elssrvc.h>
#include <roapi.h>
#define _SILENCE_EXPERIMENTAL_COROUTINE_DEPRECATION_WARNINGS
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <algorithm>
#include <chrono>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace {
using namespace TranslationService;
using namespace winrt::Windows::Data::Json;
constexpr size_t MaxResponse = 2 * 1024 * 1024, MaxText = 20000;
struct RuntimeScope {
    HRESULT hr = RoInitialize(RO_INIT_MULTITHREADED);
    ~RuntimeScope() { if (SUCCEEDED(hr)) RoUninitialize(); }
};
struct HttpHandle {
    HINTERNET value = nullptr;
    ~HttpHandle() { if (value) WinHttpCloseHandle(value); }
};
std::wstring ConfigPath() { return GetAppDataPath() + L"\\translation-preferences.json"; }
std::mutex cacheMutex;
std::map<std::wstring, Result> cache;
std::deque<std::wstring> cacheOrder;
std::wstring CacheKey(const Settings& settings, const std::wstring& source, const std::wstring& text) {
    return std::to_wstring(static_cast<int>(settings.provider)) + L"|" + source + L"|" + settings.target + L"|" +
        std::to_wstring(std::hash<std::wstring>{}(settings.deeplKey)) + L"|" + text;
}
bool ReadCache(const std::wstring& key, Result& result) {
    std::lock_guard<std::mutex> lock(cacheMutex);
    auto found = cache.find(key);
    if (found == cache.end()) return false;
    result = found->second;
    result.translationMs = 0;
    return true;
}
void StoreCache(const std::wstring& key, const Result& result) {
    std::lock_guard<std::mutex> lock(cacheMutex);
    if (!cache.emplace(key, result).second) return;
    cacheOrder.push_back(key);
    if (cacheOrder.size() > 128) { cache.erase(cacheOrder.front()); cacheOrder.pop_front(); }
}
std::wstring LoadDeepLKey() {
    std::ifstream file(std::filesystem::path(GetAppDataPath() + L"\\translation-deepl-key.dat"), std::ios::binary | std::ios::ate);
    if (!file || file.tellg() <= 0 || file.tellg() > 16384) return {};
    std::string data(static_cast<size_t>(file.tellg()), '\0'); file.seekg(0); file.read(data.data(), data.size());
    DATA_BLOB input{static_cast<DWORD>(data.size()), reinterpret_cast<BYTE*>(data.data())}, output{};
    if (!CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output)) return {};
    std::wstring key(reinterpret_cast<wchar_t*>(output.pbData), output.cbData / sizeof(wchar_t));
    SecureZeroMemory(output.pbData, output.cbData); LocalFree(output.pbData); return key;
}
void CheckQuality(Result& result) {
    static const std::wregex numbers(L"[0-9]+(?:[.,][0-9]+)*");
    auto collect = [&](const std::wstring& text) {
        std::vector<std::wstring> values;
        for (auto it = std::wsregex_iterator(text.begin(), text.end(), numbers); it != std::wsregex_iterator(); ++it) values.push_back(it->str());
        std::sort(values.begin(), values.end()); return values;
    };
    if (collect(result.original) != collect(result.translated)) result.warnings.push_back(L"译文的数字与原文不一致，请核对。");
}
bool IsLanguage(const std::wstring& code, bool source) {
    if (source && code == L"auto") return true;
    for (const auto& language : Languages()) if (code == language.code) return true;
    return false;
}
std::wstring CanonicalLanguage(std::wstring code) {
    if (code == L"zh-CN" || code == L"zh-CHS" || code == L"zh" || code == L"zh-Hans-CN") return L"zh-Hans";
    if (code == L"zh-TW" || code == L"zh-CHT" || code == L"zh-Hant-TW") return L"zh-Hant";
    if (IsLanguage(code, false)) return code;
    auto dash = code.find(L'-');
    if (dash != std::wstring::npos) code.resize(dash);
    return IsLanguage(code, false) ? code : L"";
}
std::wstring RemoteLanguage(const std::wstring& code) {
    if (code == L"zh-Hans") return L"zh-CN";
    if (code == L"zh-Hant") return L"zh-TW";
    return code;
}
bool Send(const Request& request, std::string& response, std::wstring& error,
          const std::atomic<bool>& cancelled) {
    auto failed = [&] {
        error = cancelled ? L"已取消翻译。" : L"无法连接翻译服务，请检查网络或切换翻译引擎后重试。";
        return false;
    };
    struct Pool {
        std::mutex mutex;
        HINTERNET session = WinHttpOpen(L"DeskTodo/1.7", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
            WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        std::map<std::wstring,HINTERNET> connections;
        Pool() { if(session)WinHttpSetTimeouts(session,5000,5000,10000,15000); }
    };
    // Process-lifetime handles: independent requests share connection establishment,
    // while detached cancellation-safe workers never race static handle destruction.
    static Pool* pool = new Pool;
    HINTERNET connection = nullptr;
    {
        std::lock_guard<std::mutex> lock(pool->mutex);
        if(!pool->session)return failed();
        auto& value=pool->connections[request.host];
        if(!value)value=WinHttpConnect(pool->session,request.host.c_str(),INTERNET_DEFAULT_HTTPS_PORT,0);
        connection=value;
    }
    if(!connection)return failed();
    HttpHandle handle{WinHttpOpenRequest(connection, request.body.empty() ? L"GET" : L"POST", request.path.c_str(),
        nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)};
    if (!handle.value) return failed();
    DWORD redirects = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    if (!WinHttpSetOption(handle.value, WINHTTP_OPTION_REDIRECT_POLICY, &redirects, sizeof(redirects))) return failed();
    if (cancelled) return failed();
    if (!WinHttpSendRequest(handle.value, request.headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : request.headers.c_str(),
            request.headers.empty() ? 0 : static_cast<DWORD>(-1), request.body.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(request.body.data()),
            static_cast<DWORD>(request.body.size()), static_cast<DWORD>(request.body.size()), 0) || !WinHttpReceiveResponse(handle.value, nullptr)) return failed();
    DWORD status = 0, length = sizeof(status);
    if (!WinHttpQueryHeaders(handle.value, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX, &status, &length, WINHTTP_NO_HEADER_INDEX)) return failed();
    if (status != 200) {
        if (request.provider == Provider::DeepL && (status == 401 || status == 403 || status == 456)) {
            error = status == 456 ? L"DeepL 翻译额度不足，请检查账户。" : L"DeepL API 密钥无效，请在引擎设置中检查。"; return false;
        }
        error = status == 429 ? L"翻译服务访问次数受限，请稍后重试或切换引擎。" :
            L"翻译服务返回 HTTP " + std::to_wstring(status) + L"，请切换引擎或稍后重试。";
        return false;
    }
    response.clear();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (!cancelled) {
        char buffer[16384];
        DWORD read = 0;
        if (!WinHttpReadData(handle.value, buffer, sizeof(buffer), &read)) return failed();
        if (!read) return true;
        if (response.size() + read > MaxResponse || std::chrono::steady_clock::now() > deadline) {
            error = L"翻译响应过大或超时，请缩短原文后重试。";
            return false;
        }
        response.append(buffer, read);
    }
    return failed();
}
std::wstring DecodeEntities(const std::wstring& input) {
    std::wstring output;
    for (size_t index = 0; index < input.size(); ++index) {
        if (input[index] != L'&') { output += input[index]; continue; }
        const auto end = input.find(L';', index + 1);
        if (end == std::wstring::npos || end - index > 12) { output += input[index]; continue; }
        auto entity = input.substr(index + 1, end - index - 1);
        unsigned long code = 0;
        if (entity == L"amp") code = L'&';
        else if (entity == L"quot") code = L'"';
        else if (entity == L"apos") code = L'\'';
        else if (entity == L"lt") code = L'<';
        else if (entity == L"gt") code = L'>';
        else if (entity.size() > 1 && entity[0] == L'#') {
            try {
                const bool hex = entity.size() > 2 && (entity[1] == L'x' || entity[1] == L'X');
                const auto digits = entity.substr(hex ? 2 : 1);
                size_t consumed = 0;
                code = std::stoul(digits, &consumed, hex ? 16 : 10);
                if (consumed != digits.size()) code = 0;
            } catch (...) { code = 0; }
        }
        if (!code || code > 0x10FFFF || (code >= 0xD800 && code <= 0xDFFF)) { output += input[index]; continue; }
        if (code <= 0xFFFF) output += static_cast<wchar_t>(code);
        else {
            code -= 0x10000;
            output += static_cast<wchar_t>(0xD800 + (code >> 10));
            output += static_cast<wchar_t>(0xDC00 + (code & 1023));
        }
        index = end;
    }
    return output;
}
}

const std::vector<TranslationService::Language>& TranslationService::Languages() {
    static const std::vector<Language> languages{
        {L"zh-Hans", L"简体中文"}, {L"zh-Hant", L"繁體中文"}, {L"en", L"英语"},
        {L"ja", L"日语"}, {L"ko", L"韩语"}, {L"fr", L"法语"}, {L"de", L"德语"},
        {L"es", L"西班牙语"}, {L"ru", L"俄语"}, {L"pt", L"葡萄牙语"},
        {L"it", L"意大利语"}, {L"vi", L"越南语"}, {L"th", L"泰语"},
        {L"ar", L"阿拉伯语"}, {L"hi", L"印地语"}, {L"id", L"印度尼西亚语"},
        {L"nl", L"荷兰语"}, {L"ms", L"马来语"}, {L"tr", L"土耳其语"},
        {L"uk", L"乌克兰语"}, {L"pl", L"波兰语"}, {L"sv", L"瑞典语"}};
    return languages;
}
TranslationService::Settings TranslationService::LoadSettings() {
    RuntimeScope runtime;
    Settings settings;
    settings.deeplKey = LoadDeepLKey();
    try {
        std::ifstream file(std::filesystem::path(ConfigPath()), std::ios::binary | std::ios::ate);
        const auto length = file.tellg();
        if (!file || length <= 0 || length > 8192) return settings;
        std::string bytes(static_cast<size_t>(length), '\0');
        file.seekg(0);
        if (!file.read(bytes.data(), bytes.size())) return settings;
        JsonObject json;
        if (!JsonObject::TryParse(winrt::to_hstring(bytes), json)) return settings;
        const std::wstring source = json.GetNamedString(L"source", L"auto").c_str();
        const std::wstring target = json.GetNamedString(L"target", L"zh-Hans").c_str();
        if (IsLanguage(source, true)) settings.source = source;
        if (IsLanguage(target, false)) settings.target = target;
        if (json.GetNamedString(L"provider", L"google") == L"mymemory") settings.provider = Provider::MyMemory;
        if (json.GetNamedString(L"provider", L"google") == L"deepl") settings.provider = Provider::DeepL;
        if (json.GetNamedString(L"provider", L"google") == L"offline") settings.provider = Provider::Offline;
    } catch (...) { return Settings{}; }
    return settings;
}
bool TranslationService::SaveSettings(const Settings& settings, std::wstring& error) {
    RuntimeScope runtime;
    error.clear();
    try {
        if (!IsLanguage(settings.source, true) || !IsLanguage(settings.target, false)) throw std::runtime_error("language");
        JsonObject json;
        json.SetNamedValue(L"version", JsonValue::CreateNumberValue(1));
        json.SetNamedValue(L"provider", JsonValue::CreateStringValue(settings.provider == Provider::MyMemory ? L"mymemory" :
            (settings.provider == Provider::DeepL ? L"deepl" : (settings.provider == Provider::Offline ? L"offline" : L"google"))));
        json.SetNamedValue(L"source", JsonValue::CreateStringValue(settings.source));
        json.SetNamedValue(L"target", JsonValue::CreateStringValue(settings.target));
        if (!EnsureDirectoryExists(GetAppDataPath())) throw std::runtime_error("directory");
        if (!AtomicFile::Write(ConfigPath(), winrt::to_string(json.Stringify()))) throw std::runtime_error("write");
        return true;
    } catch (...) { error = L"无法保存翻译偏好，请检查配置目录权限。"; return false; }
}
std::wstring TranslationService::DetectLanguage(const std::wstring& text) {
    MAPPING_ENUM_OPTIONS options{};
    options.Size = sizeof(options);
    options.pGuid = const_cast<GUID*>(&ELS_GUID_LANGUAGE_DETECTION);
    PMAPPING_SERVICE_INFO services = nullptr;
    DWORD count = 0;
    std::wstring language;
    if (SUCCEEDED(MappingGetServices(&options, &services, &count))) {
        if (count) {
            MAPPING_PROPERTY_BAG bag{};
            bag.Size = sizeof(bag);
            if (SUCCEEDED(MappingRecognizeText(services, text.c_str(),
                static_cast<DWORD>((std::min)(text.size(), size_t{4096})), 0, nullptr, &bag))) {
                if (bag.dwRangesCount && bag.prgResultRanges && bag.prgResultRanges[0].pData) {
                    const auto& range = bag.prgResultRanges[0];
                    const auto* data = static_cast<const wchar_t*>(range.pData);
                    const size_t capacity = range.dwDataSize / sizeof(wchar_t);
                    size_t length = 0;
                    while (length < capacity && data[length]) ++length;
                    if (length && length < capacity) language = CanonicalLanguage(std::wstring(data, length));
                }
                MappingFreePropertyBag(&bag);
            }
        }
        MappingFreeServices(services);
    }
    return language;
}
std::string TranslationService::FormEncode(const std::string& value) {
    static constexpr char hex[] = "0123456789ABCDEF";
    std::string result;
    for (unsigned char c : value) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') result += c;
        else { result += '%'; result += hex[c >> 4]; result += hex[c & 15]; }
    }
    return result;
}
std::vector<TranslationService::TextChunk> TranslationService::SplitText(const std::wstring& text, size_t maximum) {
    std::vector<TextChunk> chunks;
    if (maximum < 4) throw std::invalid_argument("chunk size");
    size_t start = 0;
    while (start < text.size()) {
        if (iswspace(text[start])) {
            size_t end = start + 1;
            while (end < text.size() && iswspace(text[end])) ++end;
            if (chunks.empty()) chunks.push_back({L"", text.substr(start, end - start)});
            else chunks.back().separator += text.substr(start, end - start);
            start = end;
            continue;
        }
        size_t end = start, bytes = 0, boundary = start;
        while (end < text.size() && text[end] != L'\r' && text[end] != L'\n') {
            const wchar_t c = text[end];
            const bool pair = c >= 0xD800 && c <= 0xDBFF && end + 1 < text.size() &&
                text[end + 1] >= 0xDC00 && text[end + 1] <= 0xDFFF;
            const size_t count = pair ? 4 : (c < 0x80 ? 1 : (c < 0x800 ? 2 : 3));
            if (bytes + count > maximum) break;
            bytes += count;
            end += pair ? 2 : 1;
            if (iswspace(c) || c == L'.' || c == L'!' || c == L'?' || c == L'。' || c == L'！' || c == L'？') boundary = end;
        }
        if (end < text.size() && text[end] != L'\r' && text[end] != L'\n' && boundary > start + (end - start) / 2) end = boundary;
        size_t trimmed = end;
        while (trimmed > start && iswspace(text[trimmed - 1])) --trimmed;
        chunks.push_back({text.substr(start, trimmed - start), text.substr(trimmed, end - trimmed)});
        start = end;
    }
    return chunks;
}
bool TranslationService::ParseResponse(Provider provider, const std::string& response, Result& result, std::wstring& error) {
    RuntimeScope runtime;
    result = {};
    error.clear();
    try {
        if (response.size() > MaxResponse) throw std::length_error("response");
        Result parsed;
        if (provider == Provider::Google) {
            JsonArray json;
            if (!JsonArray::TryParse(winrt::to_hstring(response), json) || json.Size() < 3) throw std::runtime_error("json");
            for (const auto& segment : json.GetArrayAt(0)) {
                const auto item = segment.GetArray();
                if (item.Size() < 1) throw std::runtime_error("segment");
                parsed.translated += item.GetStringAt(0).c_str();
            }
            parsed.source = CanonicalLanguage(json.GetStringAt(2).c_str());
        } else if (provider == Provider::DeepL) {
            auto json = JsonObject::Parse(winrt::to_hstring(response));
            auto values = json.GetNamedArray(L"translations");
            if (values.Size() != 1) throw std::runtime_error("count");
            auto value = values.GetObjectAt(0);
            parsed.translated = value.GetNamedString(L"text");
            auto source = std::wstring(value.GetNamedString(L"detected_source_language", L"").c_str());
            for (auto& c : source) c = static_cast<wchar_t>(towlower(c));
            parsed.source = CanonicalLanguage(source);
        } else {
            auto json = JsonObject::Parse(winrt::to_hstring(response));
            const auto status = json.GetNamedValue(L"responseStatus");
            const bool ok = (status.ValueType() == JsonValueType::Number && status.GetNumber() == 200) ||
                (status.ValueType() == JsonValueType::String && status.GetString() == L"200");
            if (!ok) { error = L"MyMemory 翻译暂不可用或免费额度已用完，请切换引擎或稍后重试。"; return false; }
            if (json.HasKey(L"quotaFinished") && json.GetNamedBoolean(L"quotaFinished")) {
                error = L"MyMemory 免费额度已用完，请切换引擎或稍后重试。"; return false;
            }
            parsed.translated = DecodeEntities(json.GetNamedObject(L"responseData").GetNamedString(L"translatedText").c_str());
        }
        if (parsed.translated.find_first_not_of(L" \t\r\n") == std::wstring::npos) throw std::runtime_error("empty");
        result = std::move(parsed);
        return true;
    } catch (...) { error = L"翻译服务返回的数据无效，请切换引擎或稍后重试。"; return false; }
}
bool TranslationService::TranslateText(const std::wstring& text, const Settings& settings,
    Result& result, std::wstring& error, const std::atomic<bool>& cancelled, const Transport& transport) {
    RuntimeScope runtime;
    const auto started = std::chrono::steady_clock::now();
    result = {}; result.original = text; result.target = settings.target; error.clear();
    if (cancelled) { error = L"已取消翻译。"; return false; }
    if (text.find_first_not_of(L" \t\r\n") == std::wstring::npos) { error = L"请在原文区域输入或粘贴要翻译的文字。"; return false; }
    if (text.size() > MaxText) { error = L"原文超过 20000 字符，请分段翻译。"; return false; }
    if (!IsLanguage(settings.source, true) || !IsLanguage(settings.target, false)) { error = L"请选择支持的源语言和目标语言。"; return false; }
    std::wstring source = settings.source;
    if (source == L"auto" && (settings.provider == Provider::MyMemory || settings.provider == Provider::Offline)) {
        source = DetectLanguage(text);
        if (source.empty()) { error = L"无法确定原文语言，请手动选择源语言后重试。"; return false; }
    }
    result.source = source;
    if (source == settings.target) { result.translated = text; return true; }
    if (settings.provider == Provider::DeepL && settings.deeplKey.empty()) { error = L"请点击“引擎设置”填写 DeepL API 密钥。"; return false; }
    const auto key = CacheKey(settings, source, text);
    if (!transport && ReadCache(key, result)) return true;
    try {
        if (settings.provider == Provider::Offline) {
            std::vector<std::wstring> translations;
            if (!OfflineTranslation::Translate({text}, source, settings.target, translations, error, cancelled)) return false;
            result.translated = std::move(translations.front());
        } else if (settings.provider == Provider::DeepL) {
            auto code = [](std::wstring value) {
                if (value == L"zh-Hans") return std::wstring(L"ZH-HANS");
                if (value == L"zh-Hant") return std::wstring(L"ZH-HANT");
                for (auto& c : value) c = static_cast<wchar_t>(towupper(c)); return value;
            };
            JsonObject body; JsonArray texts; texts.Append(JsonValue::CreateStringValue(text));
            body.SetNamedValue(L"text", texts); body.SetNamedValue(L"target_lang", JsonValue::CreateStringValue(code(settings.target)));
            body.SetNamedValue(L"preserve_formatting", JsonValue::CreateBooleanValue(true));
            body.SetNamedValue(L"split_sentences", JsonValue::CreateStringValue(L"nonewlines"));
            if (source != L"auto") body.SetNamedValue(L"source_lang", JsonValue::CreateStringValue(source.find(L"zh-") == 0 ? L"ZH" : code(source)));
            Request request{settings.provider, settings.deeplKey.size() > 3 && settings.deeplKey.substr(settings.deeplKey.size()-3) == L":fx" ? L"api-free.deepl.com" : L"api.deepl.com",
                L"/v2/translate", winrt::to_string(body.Stringify()), L"Content-Type: application/json\r\nAuthorization: DeepL-Auth-Key " + settings.deeplKey + L"\r\n"};
            std::string response; Result part;
            if (!(transport ? transport(request, response, error, cancelled) : Send(request, response, error, cancelled)) ||
                !ParseResponse(settings.provider, response, part, error)) return false;
            result.translated = part.translated; if (source == L"auto") result.source = part.source;
        } else {
            auto chunks = SplitText(text, settings.provider == Provider::Google ? 3500 : 500);
            if (settings.provider == Provider::Google) {
                // OCR line breaks are layout, not independent translation requests.
                std::vector<TextChunk> packed;
                for (auto& chunk : chunks) {
                    if (!packed.empty() && !packed.back().text.empty() && !chunk.text.empty() &&
                        winrt::to_string(packed.back().text + packed.back().separator + chunk.text).size() <= 3500) {
                        packed.back().text += packed.back().separator + chunk.text;
                        packed.back().separator = chunk.separator;
                    } else packed.push_back(std::move(chunk));
                }
                chunks = std::move(packed);
            }
            size_t requests = 0;
            for (const auto& chunk : chunks) if (!chunk.text.empty()) ++requests;
            if (requests > 64) { error = L"原文段落过多，请分段翻译。"; return false; }
            std::wstring translated, detected;
            for (const auto& chunk : chunks) {
                if (cancelled) { error = L"已取消翻译。"; return false; }
                if (chunk.text.empty()) { translated += chunk.separator; continue; }
                Request request{settings.provider, L"", L""};
                const auto query = std::wstring(winrt::to_hstring(FormEncode(winrt::to_string(chunk.text))).c_str());
                if (settings.provider == Provider::Google) {
                    request.host = L"translate.googleapis.com";
                    request.path = L"/translate_a/single?client=gtx&sl=" + RemoteLanguage(source) + L"&tl=" + RemoteLanguage(settings.target) + L"&dt=t&q=" + query;
                } else {
                    request.host = L"api.mymemory.translated.net";
                    request.path = L"/get?q=" + query + L"&langpair=" + RemoteLanguage(source) + L"%7C" + RemoteLanguage(settings.target);
                }
                std::string response;
                if (!(transport ? transport(request, response, error, cancelled) : Send(request, response, error, cancelled))) return false;
                Result part;
                if (!ParseResponse(settings.provider, response, part, error)) return false;
                translated += part.translated + chunk.separator;
                if (detected.empty() && !part.source.empty()) detected = part.source;
            }
            result.translated = std::move(translated); if (source == L"auto") result.source = detected;
        }
        if (cancelled) { result.translated.clear(); error = L"已取消翻译。"; return false; }
        CheckQuality(result);
        result.translationMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now()-started).count();
        if (!transport) StoreCache(key, result);
        return true;
    } catch (...) { error = L"翻译失败，请缩短原文或切换引擎后重试。"; return false; }
}
namespace {
// Match the service's echoed source segments to each original OCR line. Some
// responses combine or rewrite lines. Only unambiguous matches can be placed.
bool MapGoogleLines(const std::string& response, const std::vector<std::wstring>& lines,
                    const Settings& settings, std::vector<Result>& parts) {
    try {
        auto json = JsonArray::Parse(winrt::to_hstring(response));
        const auto source = settings.source == L"auto" ? CanonicalLanguage(json.GetStringAt(2).c_str()) : settings.source;
        size_t line = 0;
        std::wstring echoed, translated;
        std::vector<Result> mapped;
        for (const auto& value : json.GetArrayAt(0)) {
            auto pair = value.GetArray();
            std::wstring fragment = pair.GetStringAt(1).c_str();
            std::wstring target = pair.GetStringAt(0).c_str();
            auto trimBreaks = [](std::wstring& s) { s.erase(s.find_last_not_of(L"\r\n") + 1); };
            trimBreaks(fragment);
            trimBreaks(target);
            if (fragment.empty() && target.empty()) continue;
            if (line == lines.size() || fragment.empty()) return false;
            echoed += fragment;
            if (lines[line].compare(0, echoed.size(), echoed) != 0) return false;
            translated += target;
            if (echoed == lines[line]) {
                if (translated.find_first_not_of(L" \t\r\n") == translated.npos) return false;
                mapped.push_back({lines[line++], translated, source, settings.target});
                CheckQuality(mapped.back());
                echoed.clear();
                translated.clear();
            }
        }
        if (line != lines.size() || !echoed.empty()) return false;
        parts = std::move(mapped);
        return true;
    } catch (...) { return false; }
}

bool TranslateIndependentLines(const std::vector<OcrService::TextRegion>& blocks, const Settings& settings,
                              std::vector<Result>& parts, std::wstring& error,
                              const std::atomic<bool>& cancelled, const Transport& transport) {
    std::map<std::wstring, size_t> first;
    std::vector<size_t> pending;
    for (size_t i = 0; i < blocks.size(); ++i) {
        const auto& text = blocks[i].text;
        if (!first.emplace(text, i).second) continue;
        if (settings.source == settings.target) parts[i] = {text, text, settings.source, settings.target};
        else if (transport || !ReadCache(CacheKey(settings,settings.source,text), parts[i])) pending.push_back(i);
    }

    // Each job owns separate result slots. A slow request does not hold up
    // the next group of four. A transport error never triggers a retry storm.
    std::vector<std::vector<size_t>> jobs;
    size_t bytes = 0;
    for (size_t i : pending) {
        const size_t size = winrt::to_string(blocks[i].text).size();
        const size_t limit = settings.provider == Provider::Offline ? 16 : settings.provider == Provider::Google ? 24 : 1;
        if (jobs.empty() || jobs.back().size() >= limit || bytes + size + 1 > 3000) {
            jobs.emplace_back();
            bytes = 0;
        }
        jobs.back().push_back(i);
        bytes += size + 1;
    }
    std::atomic<size_t> next{0};
    std::atomic<bool> failed{false};
    std::mutex errorMutex;
    std::vector<std::vector<size_t>> unmapped;
    auto run = [&](const std::vector<size_t>& job, std::wstring& detail) {
        std::vector<std::wstring> lines;
        for (size_t i : job) lines.push_back(blocks[i].text);
        std::vector<Result> batch;
        if (settings.provider == Provider::Offline) {
            std::vector<std::wstring> translations;
            if (!OfflineTranslation::Translate(lines, settings.source, settings.target, translations, detail, cancelled)) return false;
            for (size_t n = 0; n < lines.size(); ++n) {
                batch.push_back({lines[n], std::move(translations[n]), settings.source, settings.target});
                CheckQuality(batch.back());
            }
        } else if (settings.provider == Provider::Google && lines.size() > 1) {
            std::wstring joined;
            for (const auto& line : lines) {
                if (!joined.empty()) joined += L'\n';
                joined += line;
            }
            const auto query = winrt::to_hstring(FormEncode(winrt::to_string(joined)));
            Request request{Provider::Google, L"translate.googleapis.com",
                L"/translate_a/single?client=gtx&sl=" + RemoteLanguage(settings.source) +
                L"&tl=" + RemoteLanguage(settings.target) + L"&dt=t&q=" + query.c_str()};
            std::string response;
            if (!(transport ? transport(request,response,detail,cancelled) : Send(request,response,detail,cancelled))) return false;
            if (!MapGoogleLines(response, lines, settings, batch)) {
                Result valid;
                if (!ParseResponse(Provider::Google, response, valid, detail)) return false;
                std::lock_guard<std::mutex> lock(errorMutex);
                for (size_t i : job) unmapped.push_back({i});
                return true;
            }
        }
        if (batch.empty()) {
            for (size_t i : job) {
                if (failed || !TranslateText(blocks[i].text,settings,parts[i],detail,cancelled,transport)) return false;
            }
        } else {
            for (size_t n = 0; n < job.size(); ++n) {
                parts[job[n]] = std::move(batch[n]);
                if (!transport && !cancelled) StoreCache(CacheKey(settings,settings.source,lines[n]), parts[job[n]]);
            }
        }
        return true;
    };
    auto consume = [&] {
        RuntimeScope runtime;
        while (!failed && !cancelled) {
            size_t n = next++;
            if (n >= jobs.size()) break;
            std::wstring detail;
            if (!run(jobs[n], detail)) {
                std::lock_guard<std::mutex> lock(errorMutex);
                if (!failed) error = std::move(detail);
                failed = true;
            }
        }
    };
    auto dispatch = [&] {
        next=0;
        std::vector<std::future<void>> workers;
        const size_t count = settings.provider == Provider::Offline ? 1 : (std::min)(size_t{4}, jobs.size());
        for (size_t n = 1; n < count; ++n) workers.push_back(std::async(std::launch::async,consume));
        consume();
        for (auto& worker : workers) worker.get();
    };
    dispatch();
    if (!failed && !cancelled && !unmapped.empty()) {
        jobs=std::move(unmapped);
        dispatch();
    }
    if (cancelled) { error = L"已取消翻译。"; return false; }
    if (failed) return false;
    for (size_t i = 0; i < blocks.size(); ++i) {
        const auto index = first.at(blocks[i].text);
        if (index != i) parts[i] = parts[index];
    }
    return true;
}
}
bool TranslationService::TranslateRegions(const std::vector<OcrService::TextRegion>& input, const Settings& settings,
    Result& result, std::wstring& error, const std::atomic<bool>& cancelled, const Transport& transport) {
    RuntimeScope runtime;
    result = {}; error.clear();
    const auto started = std::chrono::steady_clock::now();
    if (cancelled) { error = L"已取消翻译。"; return false; }
    if (!IsLanguage(settings.source,true) || !IsLanguage(settings.target,false)) { error = L"请选择支持的语言。"; return false; }
    std::vector<OcrService::TextRegion> blocks;
    for (const auto& item : input) {
        if (item.text.find_first_not_of(L" \t\r\n") != item.text.npos) blocks.push_back(item);
    }
    if (blocks.empty()) { error = L"未获取到可定位的文字区域，请重新识别。"; return false; }
    for (const auto& block:blocks) { if(!result.original.empty())result.original+=L"\r\n\r\n";result.original+=block.text; }
    if (result.original.size() > MaxText) { error = L"截图文字超过 20000 字符，请缩小选区。"; return false; }
    Settings regionSettings=settings;
    if(regionSettings.source==L"auto" && (settings.provider==Provider::Offline || settings.provider==Provider::MyMemory)) {
        regionSettings.source=DetectLanguage(result.original);
        if(regionSettings.source.empty()){error=L"无法确定截图语言，请选择源语言后重试。";return false;}
    }
    std::vector<Result> parts(blocks.size());
    if (settings.provider == Provider::DeepL) {
        if (settings.deeplKey.empty() || settings.deeplKey.find_first_of(L"\r\n") != std::wstring::npos) {
            error=L"请在引擎设置中填写有效的 DeepL API 密钥。"; return false;
        }
        std::wstring context;
        for (const auto& block:blocks) context+=block.text+L"\n";
        for (size_t base=0;base<blocks.size();base+=50) {
            if (cancelled) { error=L"已取消翻译。"; return false; }
            const auto count=(std::min)(size_t{50},blocks.size()-base);
            JsonObject body; JsonArray texts;
            for (size_t n=0;n<count;++n) texts.Append(JsonValue::CreateStringValue(blocks[base+n].text));
            auto code=[](std::wstring value) { if (value==L"zh-Hans") return std::wstring(L"ZH-HANS"); if (value==L"zh-Hant") return std::wstring(L"ZH-HANT"); for(auto& c:value)c=static_cast<wchar_t>(towupper(c));return value; };
            body.SetNamedValue(L"text",texts); body.SetNamedValue(L"target_lang",JsonValue::CreateStringValue(code(settings.target)));
            body.SetNamedValue(L"context",JsonValue::CreateStringValue(context));
            body.SetNamedValue(L"preserve_formatting",JsonValue::CreateBooleanValue(true));
            body.SetNamedValue(L"split_sentences",JsonValue::CreateStringValue(L"nonewlines"));
            if(settings.source!=L"auto") body.SetNamedValue(L"source_lang",JsonValue::CreateStringValue(settings.source.find(L"zh-")==0?L"ZH":code(settings.source)));
            Request request{settings.provider,settings.deeplKey.size()>3&&settings.deeplKey.substr(settings.deeplKey.size()-3)==L":fx"?L"api-free.deepl.com":L"api.deepl.com",L"/v2/translate",winrt::to_string(body.Stringify()),
                L"Content-Type: application/json\r\nAuthorization: DeepL-Auth-Key "+settings.deeplKey+L"\r\n"};
            if(request.body.size()>128*1024){error=L"DeepL 请求超出大小限制，请缩小截图选区。";return false;}
            std::string response;
            if(!(transport?transport(request,response,error,cancelled):Send(request,response,error,cancelled))) return false;
            try {
                auto values=JsonObject::Parse(winrt::to_hstring(response)).GetNamedArray(L"translations");
                if(values.Size()!=count) throw std::runtime_error("count");
                for(size_t n=0;n<count;++n){
                    auto value=values.GetObjectAt(static_cast<uint32_t>(n)); auto& part=parts[base+n];
                    part.original=blocks[base+n].text; part.translated=value.GetNamedString(L"text"); part.target=settings.target;
                    if(part.translated.empty())throw std::runtime_error("empty");
                    auto detected=std::wstring(value.GetNamedString(L"detected_source_language",L"").c_str());
                    for(auto& c:detected)c=static_cast<wchar_t>(towlower(c));part.source=CanonicalLanguage(detected);CheckQuality(part);
                }
            } catch(...){error=L"DeepL 返回的区域数量或译文不完整，已停止原位贴译。";return false;}
        }
    } else if (!TranslateIndependentLines(blocks,regionSettings,parts,error,cancelled,transport)) {
        return false;
    }
    if (cancelled) { error=L"已取消翻译。"; return false; }
    result.original.clear();
    for (size_t n=0;n<blocks.size();++n) {
        if (!result.original.empty()) { result.original+=L"\r\n\r\n"; result.translated+=L"\r\n\r\n"; }
        result.original+=blocks[n].text; result.translated+=parts[n].translated;
        result.regions.push_back({blocks[n].bounds,blocks[n].text,parts[n].translated,blocks[n].confidence,
            blocks[n].confidence < .75f || !parts[n].warnings.empty()});
        result.warnings.insert(result.warnings.end(),parts[n].warnings.begin(),parts[n].warnings.end());
        if (blocks[n].confidence < .75f) result.warnings.push_back(L"部分原文识别置信度较低，请核对原文。");
        if (result.source.empty()) result.source=parts[n].source;
    }
    result.target=settings.target;
    result.translationMs=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now()-started).count();
    return !cancelled;
}
bool TranslationService::TranslateBitmap(HBITMAP bitmap, const Settings& settings,
    Result& result, std::wstring& error, const std::atomic<bool>& cancelled, const Transport& transport,
    const RecognitionCallback& onRecognized) {
    RuntimeScope runtime; result = {}; error.clear();
    if (cancelled) { error = L"已取消翻译。"; return false; }
    std::wstring text; std::vector<OcrService::TextRegion> regions;
    if (settings.provider==Provider::Offline) OfflineTranslation::PrepareForScreenshot(settings.source,settings.target);
    const auto started = std::chrono::steady_clock::now();
    if (!OcrService::RecognizeRegionsForLanguage(bitmap,text,error,settings.source,regions)) return false;
    if (cancelled) { error = L"已取消翻译。"; return false; }
    if (onRecognized) onRecognized(regions);
    const auto elapsed=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now()-started).count();
    const bool success=TranslateRegions(regions,settings,result,error,cancelled,transport);
    result.ocrMs=elapsed;
    return success;
}
bool TranslationService::SaveDeepLKey(const std::wstring& key, std::wstring& error) {
    error.clear();
    if (key.empty() || key.size()>512 || key.find_first_of(L"\r\n") != std::wstring::npos) { error=L"请输入有效的 DeepL API 密钥。"; return false; }
    DATA_BLOB input{static_cast<DWORD>(key.size()*sizeof(wchar_t)), reinterpret_cast<BYTE*>(const_cast<wchar_t*>(key.data()))}, output{};
    if (!CryptProtectData(&input,L"DeskTodo DeepL",nullptr,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&output)) { error=L"无法加密密钥。"; return false; }
    std::string bytes(reinterpret_cast<char*>(output.pbData),output.cbData);
    SecureZeroMemory(output.pbData,output.cbData); LocalFree(output.pbData);
    const bool ok=EnsureDirectoryExists(GetAppDataPath()) && AtomicFile::Write(GetAppDataPath()+L"\\translation-deepl-key.dat",bytes);
    if (!ok) error=L"无法保存密钥。"; return ok;
}
