#include "Services/TranslationService.h"
#include "Window/TranslationOverlayWindow.h"
#include <fstream>
#include <filesystem>
#include <ole2.h>
#include <iostream>
#include <stdexcept>
#include <thread>
#define _SILENCE_EXPERIMENTAL_COROUTINE_DEPRECATION_WARNINGS
#include <winrt/base.h>

int main(int argc, char** argv) {
    if (argc>1 && std::string(argv[1])=="--offline-languages") {
        using namespace TranslationService;
        CoInitializeEx(nullptr,COINIT_MULTITHREADED);
        struct Sample { const wchar_t* language; const wchar_t* sentence; };
        const Sample samples[]={{L"en",L"The train leaves at 10:30."},{L"zh-Hans",L"火车在10:30出发。"},
            {L"ja",L"列車は10:30に出発します。"},{L"ko",L"기차는 10:30에 출발합니다."},
            {L"fr",L"Le train part à 10:30."},{L"de",L"Der Zug fährt um 10:30 ab."},
            {L"es",L"El tren sale a las 10:30."}};
        Settings settings; settings.provider=Provider::Offline;
        std::atomic<bool> cancelled{false};
        auto denyHttp=[](const Request&,std::string&,std::wstring&,const std::atomic<bool>&){return false;};
        for (auto source:samples) for (auto target:samples) {
            settings.source=source.language; settings.target=target.language;
            if (settings.source==settings.target) continue;
            Result result; std::wstring error;
            if (!TranslateText(source.sentence,settings,result,error,cancelled,denyHttp) ||
                result.translated.empty() || result.translated==source.sentence) {
                std::cerr<<winrt::to_string(settings.source)<<" -> "<<winrt::to_string(settings.target)
                         <<" failed: "<<winrt::to_string(error); return 1;
            }
            std::cout<<winrt::to_string(settings.source)<<" -> "<<winrt::to_string(settings.target)
                     <<": "<<winrt::to_string(result.translated)<<std::endl;
        }
        return 0;
    }
    if (argc>1 && std::string(argv[1])=="--google-regions") {
        CoInitializeEx(nullptr,COINIT_MULTITHREADED);
        using namespace TranslationService;
        Settings settings; settings.source=L"en";
        std::vector<OcrService::TextRegion> rows{{{0,0,150,20},L"Save the file",1},{{0,30,150,50},L"Open the window",1}};
        Result result; std::wstring error; std::atomic<bool> cancelled{false};
        if (!TranslateRegions(rows,settings,result,error,cancelled)) { std::cerr<<winrt::to_string(error); return 1; }
        std::cout<<winrt::to_string(result.translated)<<" ["<<result.translationMs<<" ms]\n";
        return result.regions.size()==2 && result.regions[0].translated.find(L"文件")!=std::wstring::npos &&
            result.regions[1].translated.find(L"窗")!=std::wstring::npos ? 0 : 2;
    }
    if(argc>1&&std::string(argv[1])=="--memory") {
        CoInitializeEx(nullptr,COINIT_MULTITHREADED);
        TranslationService::Settings settings;settings.provider=TranslationService::Provider::MyMemory;settings.source=L"en";
        TranslationService::Result result;std::wstring error;std::atomic<bool> cancelled{false};
        if(!TranslationService::TranslateText(L"Hello world!",settings,result,error,cancelled)){std::cerr<<winrt::to_string(error);return 1;}
        std::cout<<"MyMemory: "<<winrt::to_string(result.translated)<<" ["<<result.translationMs<<" ms]\n";return 0;
    }
    if (argc > 1 && std::string(argv[1]) == "--offline") {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        using namespace TranslationService;
        Settings settings; settings.provider=Provider::Offline; settings.source=L"en";
        std::atomic<bool> cancelled{false}; Result result; std::wstring error;
        struct Case { std::wstring text; std::vector<std::wstring> terms; };
        std::vector<Case> cases{{L"Do not disconnect the power supply. The temperature must stay below 80 degrees.",{L"电源",L"80",L"温度"}},
            {L"Save the file before you close the window.",{L"保存",L"文件"}},
            {L"The meeting starts at 10:30 on Monday.",{L"10",L"30"}}};
        for (const auto& sample:cases) {
            if (!TranslateText(sample.text,settings,result,error,cancelled)) { std::cerr<<winrt::to_string(error); return 1; }
            for (const auto& term:sample.terms) if (result.translated.find(term)==std::wstring::npos) { std::cerr<<"Missing term: "<<winrt::to_string(term)<<" in "<<winrt::to_string(result.translated); return 2; }
            std::cout<<winrt::to_string(sample.text)<<" -> "<<winrt::to_string(result.translated)<<" ["<<result.translationMs<<" ms]\n";
        }
        if (!TranslateText(cases.back().text,settings,result,error,cancelled)||result.translationMs!=0) return 3;
        settings.source=L"zh-Hans"; settings.target=L"en";
        if (!TranslateText(L"请保存文件，不要关闭电源。",settings,result,error,cancelled)) { std::cerr<<winrt::to_string(error); return 4; }
        std::cout<<"Chinese -> English: "<<winrt::to_string(result.translated)<<" ["<<result.translationMs<<" ms]\n";
        if (result.translated.find(L"not")==std::wstring::npos) return 5;
        settings.source=L"en"; settings.target=L"zh-Hans";
        std::vector<OcrService::TextRegion> labels;
        for (const auto* label : {L"Open the file", L"Close the window", L"Save changes", L"Cancel download",
                L"Add a folder", L"Check for updates", L"Select a language", L"Search for files",
                L"Print the document", L"Copy the link", L"Show all items", L"Delete the shortcut"}) {
            LONG y = static_cast<LONG>(labels.size()) * 28;
            labels.push_back({{10,y,220,y+22},label,1.f});
        }
        if (!TranslateRegions(labels,settings,result,error,cancelled) || result.regions.size()!=labels.size()) return 8;
        std::cout << "12 distinct labels, warm model: " << result.translationMs << " ms\n";
        for (size_t i=0;i<labels.size();++i)
            if (result.regions[i].original!=labels[i].text || result.regions[i].translated.empty() ||
                !EqualRect(&result.regions[i].bounds,&labels[i].bounds)) return 9;
        if (!TranslateRegions(labels,settings,result,error,cancelled)) return 10;
        std::cout << "12 labels repeated: " << result.translationMs << " ms\n";
        HDC screen=GetDC(nullptr),dc=CreateCompatibleDC(screen);
        HBITMAP screenshot=CreateCompatibleBitmap(screen,800,180);ReleaseDC(nullptr,screen);
        auto old=SelectObject(dc,screenshot);RECT background{0,0,800,180};FillRect(dc,&background,GetSysColorBrush(COLOR_WINDOW));
        HFONT font=CreateFontW(-32,0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH,L"Segoe UI");
        auto oldFont=SelectObject(dc,font);TextOutW(dc,25,45,L"Hello world!",12);TextOutW(dc,430,45,L"Save the file",13);
        SelectObject(dc,oldFont);SelectObject(dc,old);DeleteObject(font);DeleteDC(dc);GdiFlush();
        settings.source=L"en";settings.target=L"zh-Hans";
        int httpRequests=0;
        auto forbiddenHttp=[&](const Request&,std::string&,std::wstring&,const std::atomic<bool>&){++httpRequests;return false;};
        if(!TranslateBitmap(screenshot,settings,result,error,cancelled,forbiddenHttp)||result.regions.size()<2||httpRequests){std::cerr<<"Offline layout pipeline: "<<winrt::to_string(error);DeleteObject(screenshot);return 6;}
        std::cout << "Two-column screenshot: OCR " << result.ocrMs << " ms, translation " << result.translationMs << " ms\n";
        HBITMAP overlay=nullptr;
        if(!TranslationOverlayWindow::Render(screenshot,result.regions,overlay,error)){std::cerr<<winrt::to_string(error);DeleteObject(screenshot);return 7;}
        wchar_t output[32768]{};
        if(GetEnvironmentVariableW(L"DESKTODO_OVERLAY_PREVIEW",output,32768)){
            BITMAPINFO info{};info.bmiHeader={sizeof(BITMAPINFOHEADER),800,-180,1,32,BI_RGB};
            std::vector<BYTE> pixels(800*180*4);HDC reader=GetDC(nullptr);GetDIBits(reader,overlay,0,180,pixels.data(),&info,DIB_RGB_COLORS);ReleaseDC(nullptr,reader);
            BITMAPFILEHEADER file{};file.bfType=0x4D42;file.bfOffBits=sizeof(file)+sizeof(BITMAPINFOHEADER);file.bfSize=file.bfOffBits+static_cast<DWORD>(pixels.size());
            std::ofstream stream(std::filesystem::path(output),std::ios::binary);stream.write(reinterpret_cast<char*>(&file),sizeof(file));stream.write(reinterpret_cast<char*>(&info.bmiHeader),sizeof(BITMAPINFOHEADER));stream.write(reinterpret_cast<char*>(pixels.data()),pixels.size());
        }
        for(const auto& region:result.regions)std::cout<<"Region "<<region.bounds.left<<","<<region.bounds.top<<": "<<winrt::to_string(region.original)<<" -> "<<winrt::to_string(region.translated)<<'\n';
        DeleteObject(overlay);DeleteObject(screenshot);
        screen=GetDC(nullptr); dc=CreateCompatibleDC(screen);
        screenshot=CreateCompatibleBitmap(screen,666,81); ReleaseDC(nullptr,screen);
        old=SelectObject(dc,screenshot); background={0,0,666,81}; FillRect(dc,&background,GetSysColorBrush(COLOR_WINDOW));
        font=CreateFontW(-16,0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY,DEFAULT_PITCH,L"Arial");
        oldFont=SelectObject(dc,font);
        const std::wstring prompt=L"We apologize for the interruption, please prove that you are not a";
        TextOutW(dc,10,14,prompt.c_str(),static_cast<int>(prompt.size())); TextOutW(dc,10,33,L"robot:",6);
        SelectObject(dc,oldFont);SelectObject(dc,old);DeleteObject(font);DeleteDC(dc);GdiFlush();
        if (!TranslateBitmap(screenshot,settings,result,error,cancelled,forbiddenHttp)) return 11;
        size_t kept=0;
        if (!TranslationOverlayWindow::Render(screenshot,result.regions,overlay,error,&kept)) {
            std::cerr<<"Compact two-line fixture: "<<winrt::to_string(error);return 12;
        }
        std::cout<<"666x81 small two-line selection: "<<result.regions.size()<<" OCR regions, "<<kept<<" retained.\n";
        DeleteObject(overlay); DeleteObject(screenshot);
        std::cout<<"Actual OCR -> offline model -> positioned rendering passed; zero HTTP calls.\n";
        std::cout<<"Offline bidirectional translation and cache passed; no HTTP transport is used.\n"; return 0;
    }
    if (argc < 2 || std::string(argv[1]) != "--live") {
        std::cout << "Pass --live to translate synthetic test text over the network.\n";
        return 0;
    }
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    HBITMAP bitmap = nullptr;
    try {
        using namespace TranslationService;
        HDC screen = GetDC(nullptr), dc = CreateCompatibleDC(screen);
        bitmap = CreateCompatibleBitmap(screen, 600, 130);
        ReleaseDC(nullptr, screen);
        auto old = SelectObject(dc, bitmap);
        RECT rect{0, 0, 600, 130};
        FillRect(dc, &rect, GetSysColorBrush(COLOR_WINDOW));
        HFONT font = CreateFontW(-36, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        auto oldFont = SelectObject(dc, font);
        SetTextColor(dc, RGB(0, 0, 0));
        SetBkColor(dc, RGB(255, 255, 255));
        TextOutW(dc, 20, 40, L"Hello world!", 12);
        SelectObject(dc, oldFont);
        SelectObject(dc, old);
        DeleteObject(font);
        DeleteDC(dc);
        GdiFlush();
        Settings settings;
        settings.source = L"en";
        Result result;
        std::wstring error;
        std::atomic<bool> cancelled{false};
        bool screenshotTranslated = false;
        std::thread worker([&] { screenshotTranslated = TranslateBitmap(bitmap, settings, result, error, cancelled); });
        worker.join();
        if (!screenshotTranslated) throw std::runtime_error(winrt::to_string(error));
        if (result.original.find(L"Hello") == std::wstring::npos || result.translated.find(L"世界") == std::wstring::npos)
            throw std::runtime_error("synthetic English screenshot did not translate to Chinese");
        std::cout << "Local OCR -> Google Chinese: " << winrt::to_string(result.original) << " -> " << winrt::to_string(result.translated) << '\n';
        settings.source = L"auto";
        settings.target = L"ja";
        if (!TranslateText(L"Hello world!", settings, result, error, cancelled) || result.translated.find(L"世界") == std::wstring::npos)
            throw std::runtime_error(winrt::to_string(error) + " Japanese translation failed");
        std::cout << "Google Japanese: " << winrt::to_string(result.translated) << '\n';
        settings.provider = Provider::MyMemory;
        settings.target = L"zh-Hans";
        if (!TranslateText(L"This is a simple sentence. Hello world!", settings, result, error, cancelled) || result.translated.empty())
            throw std::runtime_error(winrt::to_string(error));
        std::cout << "Local language detection -> MyMemory Chinese: " << winrt::to_string(result.translated) << '\n';
        DeleteObject(bitmap);
        std::cout << "Live translation passed using only synthetic input; no Youdao service.\n";
        return 0;
    } catch (const std::exception& error) {
        if (bitmap) DeleteObject(bitmap);
        std::cerr << error.what() << '\n';
        return 1;
    }
}
