#include "Services/TranslationService.h"
#include "Services/OcrService.h"
#include "Services/DesktopPathService.h"
#include <objbase.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#define _SILENCE_EXPERIMENTAL_COROUTINE_DEPRECATION_WARNINGS
#include <winrt/base.h>

namespace {
int checks = 0, ocrCalls = 0;
std::wstring ocrLanguage;
void Check(bool ok, const char* message) {
    ++checks;
    if (!ok) throw std::runtime_error(message);
}
constexpr char GoogleFixture[] = R"([[["你好","Hello"],["世界 🌍","world"]],null,"en"])";
constexpr char MemoryFixture[] = R"({"responseStatus":200,"quotaFinished":false,"responseData":{"translatedText":"你好 &amp; &#x1F30D; &#39;世界&#39;"}})";
}
bool OcrService::RecognizeBitmapForLanguage(HBITMAP bitmap, std::wstring& text,
    std::wstring& error, const std::wstring& tag) {
    ++ocrCalls;
    ocrLanguage = tag;
    text.clear();
    if (!bitmap) { error = L"invalid bitmap"; return false; }
    text = L"Hello world!";
    return true;
}
bool OcrService::RecognizeRegionsForLanguage(HBITMAP bitmap,std::wstring& text,std::wstring& error,
    const std::wstring& tag,std::vector<TextRegion>& regions) {
    regions.clear(); if (!RecognizeBitmapForLanguage(bitmap,text,error,tag)) return false;
    regions.push_back({{0,0,80,40},text,1}); return true;
}
int main() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (!GetEnvironmentVariableW(L"DESKTODO_DATA_ROOT", nullptr, 0)) {
        wchar_t temp[MAX_PATH]{};
        GetTempPathW(MAX_PATH, temp);
        const auto isolated = std::wstring(temp) + L"DeskTodoTranslationSmoke-" + std::to_wstring(GetCurrentProcessId());
        SetEnvironmentVariableW(L"DESKTODO_DATA_ROOT", isolated.c_str());
    }
    HBITMAP bitmap = nullptr;
    try {
        using namespace TranslationService;
        Check(FormEncode("a+b/= &\r\n") == "a%2Bb%2F%3D%20%26%0D%0A", "reserved query characters are encoded");
        Result result;
        std::wstring error;
        Check(ParseResponse(Provider::Google, GoogleFixture, result, error), "Google segmented response parses");
        Check(result.translated == L"你好世界 🌍" && result.source == L"en", "Unicode segments and detected language");
        Check(ParseResponse(Provider::MyMemory, MemoryFixture, result, error) &&
            result.translated == L"你好 & 🌍 '世界'", "MyMemory response and HTML entities");
        Check(ParseResponse(Provider::MyMemory, R"({"responseStatus":"200","responseData":{"translatedText":"ok"}})", result, error), "string response status accepted");
        for (const char* invalid : {"bad json", "[]", "[[],null,\"en\"]", "[[[null]],null,\"en\"]", "[[[\"ok\"],[]],null,\"en\"]"})
            Check(!ParseResponse(Provider::Google, invalid, result, error) && result.translated.empty() && !error.empty(), "invalid or partial Google results are discarded");
        for (const char* invalid : {"bad json", "{}", R"({"responseStatus":429})", R"({"responseStatus":200,"quotaFinished":true})",
                R"({"responseStatus":200,"responseData":{"translatedText":" "}})"})
            Check(!ParseResponse(Provider::MyMemory, invalid, result, error) && result.translated.empty() && !error.empty(), "invalid, quota or empty memory results are rejected");
        const std::wstring original = L"  Hello world!\r\n\r\n你好 🌍  bonjour le monde.\n";
        std::wstring rebuilt;
        for (const auto& chunk : SplitText(original, 12)) {
            Check(winrt::to_string(chunk.text).size() <= 12, "chunks obey UTF-8 bytes without splitting surrogate pairs");
            rebuilt += chunk.text + chunk.separator;
        }
        Check(rebuilt == original, "chunking preserves every character, space and CRLF");
        Check(DetectLanguage(L"This is an English sentence about translating a screenshot into another language.") == L"en", "local Windows language detection");
        Settings settings;
        std::atomic<bool> cancelled{false};
        int requests = 0;
        auto transport = [&](const Request& request, std::string& response, std::wstring&, const std::atomic<bool>&) {
            ++requests;
            Check(request.host == L"translate.googleapis.com" && request.path.find(L"sl=auto&tl=zh-CN") != std::wstring::npos,
                "default provider is keyless and auto-detects language");
            Check(request.path.find(L"q=Hello%20world%21") != std::wstring::npos && request.path.find(L"base64") == std::wstring::npos,
                "only recognized UTF-8 text is transmitted, never the screenshot");
            response = GoogleFixture;
            return true;
        };
        Check(TranslateText(L"Hello world!", settings, result, error, cancelled, transport) && requests == 1,
            "no credentials are required for text translation");
        Check(result.original == L"Hello world!" && result.target == L"zh-Hans", "original text and requested language preserved");
        HDC screen = GetDC(nullptr);
        bitmap = CreateCompatibleBitmap(screen, 80, 40);
        ReleaseDC(nullptr, screen);
        Check(TranslateBitmap(bitmap, settings, result, error, cancelled, transport) && ocrCalls == 1 && ocrLanguage == L"auto",
            "screenshot goes through local OCR before text-only translation");
        Check(!TranslateBitmap(nullptr, settings, result, error, cancelled, transport) && result.translated.empty(), "invalid screenshot never produces a stale translation");
        const auto before = requests;
        cancelled = true;
        Check(!TranslateText(L"Hello world!", settings, result, error, cancelled, transport) && requests == before, "cancelled job cannot start requests");
        cancelled = false;
        Check(!TranslateText(L"  \r\n", settings, result, error, cancelled, transport) && requests == before, "empty input rejected before network");
        Check(!TranslateText(std::wstring(20001, L'x'), settings, result, error, cancelled, transport) && requests == before, "excessive input rejected before network");
        auto same = settings;
        same.source = same.target;
        Check(TranslateText(L"你好", same, result, error, cancelled, transport) && requests == before && result.translated == L"你好", "same-language input stays local");
        auto invalid = settings;
        invalid.target = L"invalid";
        Check(!TranslateText(L"hello", invalid, result, error, cancelled, transport) && requests == before, "unsupported language is rejected");
        auto cancelling = [&](const Request&, std::string& response, std::wstring&, const std::atomic<bool>&) {
            response = GoogleFixture;
            cancelled = true;
            return true;
        };
        Check(!TranslateText(L"Hello", settings, result, error, cancelled, cancelling) && result.translated.empty(), "late completion cannot publish cancelled result");
        cancelled = false;
        int partials = 0;
        auto partial = [&](const Request&, std::string& response, std::wstring& transportError, const std::atomic<bool>&) {
            response = GoogleFixture;
            if (++partials == 2) { transportError = L"offline"; return false; }
            return true;
        };
        Check(!TranslateText((std::wstring(3600,L'x') + L"\nSecond line"), settings, result, error, cancelled, partial) &&
            result.translated.empty() && result.original == (std::wstring(3600,L'x') + L"\nSecond line"), "network failure keeps original but discards partial translation");
        auto memory = settings;
        memory.provider = Provider::MyMemory;
        memory.source = L"en";
        memory.target = L"ja";
        auto memoryTransport = [&](const Request& request, std::string& response, std::wstring&, const std::atomic<bool>&) {
            Check(request.host == L"api.mymemory.translated.net" && request.path.find(L"langpair=en%7Cja") != std::wstring::npos,
                "alternative provider uses selected source and target");
            response = MemoryFixture;
            return true;
        };
        Check(TranslateText(L"Hello world!", memory, result, error, cancelled, memoryTransport), "alternative provider translates independently");
        Check(SaveSettings(memory, error), "save only provider and language preferences");
        const auto loaded = LoadSettings();
        Check(loaded.source == L"en" && loaded.target == L"ja" && loaded.provider == Provider::MyMemory, "preferences roundtrip");
        const auto path = std::filesystem::path(GetAppDataPath()) / L"translation-preferences.json";
        { std::ofstream corrupt(path, std::ios::binary | std::ios::trunc); corrupt << "damaged"; }
        Check(LoadSettings().source == L"auto" && LoadSettings().target == L"zh-Hans", "corrupt preferences safely use defaults");
        int multilineRequests=0;
        auto multiline=[&](const Request&,std::string& response,std::wstring&,const std::atomic<bool>&) { ++multilineRequests; response=GoogleFixture; return true; };
        Check(TranslateText(L"First line\nSecond line\nThird line",settings,result,error,cancelled,multiline)&&multilineRequests==1,
            "OCR newlines are translated in one context-preserving request");
        Settings deepl; deepl.provider=Provider::DeepL; deepl.deeplKey=L"contract-key:fx";
        int deeplRequests=0;
        auto deeplTransport=[&](const Request& request,std::string& response,std::wstring&,const std::atomic<bool>&) {
            ++deeplRequests;
            Check(request.host==L"api-free.deepl.com" && request.path==L"/v2/translate" &&
                request.headers.find(L"DeepL-Auth-Key contract-key:fx")!=std::wstring::npos && !request.body.empty(),"DeepL uses official authenticated POST");
            Check(request.body.find("contract-key")==std::string::npos,"DeepL secret is never in request body");
            response=R"({"translations":[{"detected_source_language":"EN","text":"你好"}]})"; return true;
        };
        Check(TranslateText(L"Hello",deepl,result,error,cancelled,deeplTransport)&&result.translated==L"你好"&&deeplRequests==1,"DeepL response contract");
        deepl.deeplKey.clear();
        Check(!TranslateText(L"Hello",deepl,result,error,cancelled,deeplTransport)&&deeplRequests==1,"missing DeepL key never sends content");
        deepl.deeplKey=L"contract-key:fx";
        std::vector<OcrService::TextRegion> blocks{{{0,0,100,20},L"Hello",1},{{300,0,400,20},L"World",1}};
        int batchRequests=0;
        auto batch=[&](const Request& request,std::string& response,std::wstring&,const std::atomic<bool>&) {
            ++batchRequests; Check(request.body.find("context")!=std::string::npos && request.body.find("World")!=std::string::npos,"DeepL batch includes screenshot context");
            response=R"({"translations":[{"text":"你好","detected_source_language":"EN"},{"text":"世界","detected_source_language":"EN"}]})"; return true;
        };
        Check(TranslateRegions(blocks,deepl,result,error,cancelled,batch)&&batchRequests==1&&result.regions.size()==2&&
            result.regions[1].bounds.left==300&&result.regions[1].translated==L"世界","DeepL batches separate columns without losing geometry or order");
        std::vector<OcrService::TextRegion> rows{
            {{3,10,450,30},L"Keep this entire original sentence on its own line.",1},
            {{4,32,380,52},L"Keep the next sentence at its own position.",1},
            {{4,64,380,84},L"Keep the next sentence at its own position.",1}};
        std::atomic<int> calls{0};
        auto googleRows=[&](const Request& req,std::string& response,std::wstring&,const std::atomic<bool>&) {
            ++calls;
            Check(req.path.find(L"%0A")!=req.path.npos,"separate OCR rows travel in one Google request");
            response=R"([[["第一行。\n","Keep this entire original sentence on its own line.\n"],["第二行。","Keep the next sentence at its own position."]],null,"en"])";
            return true;
        };
        Check(TranslateRegions(rows,settings,result,error,cancelled,googleRows) && calls==1 && result.regions.size()==3 &&
            EqualRect(&result.regions[0].bounds,&rows[0].bounds) && EqualRect(&result.regions[1].bounds,&rows[1].bounds) &&
            result.regions[0].translated==L"第一行。" && result.regions[2].translated==L"第二行。",
            "long lines keep geometry; duplicate text is translated once and mapped to both positions");
        calls=0;
        auto ambiguous=[&](const Request& req,std::string& response,std::wstring&,const std::atomic<bool>&) {
            ++calls;
            if (req.path.find(L"%0A")!=req.path.npos) response=R"([[["混合译文","different source"]],null,"en"])";
            else response=req.path.find(L"q=Hello")!=req.path.npos ? R"([[["你好","Hello"]],null,"en"])" : R"([[["世界","World"]],null,"en"])";
            return true;
        };
        Check(TranslateRegions(blocks,settings,result,error,cancelled,ambiguous) && calls==3 &&
            result.regions[0].translated==L"你好" && result.regions[1].translated==L"世界",
            "ambiguous source echoes cannot attach a translation to the wrong line");
        calls=0;
        auto unavailable=[&](const Request&,std::string&,std::wstring& detail,const std::atomic<bool>&) {
            ++calls; detail=L"rate limited"; return false;
        };
        Check(!TranslateRegions(blocks,settings,result,error,cancelled,unavailable) && calls==1 &&
            result.translated.empty() && error==L"rate limited","failed network batch is never replayed per line");
        Check(SaveDeepLKey(L"contract-key:fx",error)&&LoadSettings().deeplKey==L"contract-key:fx","DeepL key encrypted storage roundtrip");
        DeleteFileW((std::filesystem::path(GetAppDataPath())/L"translation-deepl-key.dat").c_str());
        DeleteFileW(path.c_str());
        DeleteObject(bitmap);
        std::cout << "Translation: " << checks << " offline contract checks passed.\n";
        return 0;
    } catch (const std::exception& error) {
        if (bitmap) DeleteObject(bitmap);
        std::cerr << error.what() << '\n';
        return 1;
    }
}
