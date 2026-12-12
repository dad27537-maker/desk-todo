#include "OfflineTranslation.h"
#define _SILENCE_EXPERIMENTAL_COROUTINE_DEPRECATION_WARNINGS
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <Windows.h>
#include <filesystem>
#include <mutex>
#include <chrono>

namespace {
class Worker {
    HANDLE input_ = nullptr, output_ = nullptr, process_ = nullptr, job_ = nullptr;
    std::mutex mutex_;
    void Stop() {
        if (job_) { TerminateJobObject(job_, 0); CloseHandle(job_); job_ = nullptr; }
        if (input_) { CloseHandle(input_); input_ = nullptr; }
        if (output_) { CloseHandle(output_); output_ = nullptr; }
        if (process_) { WaitForSingleObject(process_, 1000); CloseHandle(process_); process_ = nullptr; }
    }
    bool Start(const wchar_t* modelPair=L"") {
        wchar_t executable[32768]{};
        GetModuleFileNameW(nullptr, executable, 32768);
        auto root = std::filesystem::path(executable).parent_path() / L"translation";
        auto python = root / L"runtime/python.exe";
        if (!std::filesystem::exists(python) || !std::filesystem::exists(root / L"offline_worker.py")) return false;
        SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
        HANDLE read = nullptr, write = nullptr;
        if (!CreatePipe(&read, &input_, &security, 0)) return false;
        if (!CreatePipe(&output_, &write, &security, 0)) { CloseHandle(read); Stop(); return false; }
        SetHandleInformation(input_, HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(output_, HANDLE_FLAG_INHERIT, 0);
        HANDLE errors = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                   &security, OPEN_EXISTING, 0, nullptr);
        STARTUPINFOW startup{sizeof(startup)};
        startup.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
        startup.wShowWindow = SW_HIDE; startup.hStdInput = read; startup.hStdOutput = write; startup.hStdError = errors;
        PROCESS_INFORMATION process{};
        std::wstring command = L"\"" + python.wstring() + L"\" -I -u \"" + (root / L"offline_worker.py").wstring() +
            L"\" \"" + (root / L"models").wstring() + L"\"" + modelPair;
        job_ = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        bool ready = job_ && SetInformationJobObject(job_, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
        ready = ready && CreateProcessW(python.c_str(), command.data(), nullptr, nullptr, TRUE,
            CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, root.c_str(), &startup, &process);
        CloseHandle(read); CloseHandle(write); if (errors != INVALID_HANDLE_VALUE) CloseHandle(errors);
        if (!ready) { Stop(); return false; }
        process_ = process.hProcess;
        if (!AssignProcessToJobObject(job_, process_)) { TerminateProcess(process_, 1); CloseHandle(process.hThread); Stop(); return false; }
        ResumeThread(process.hThread); CloseHandle(process.hThread);
        return true;
    }
public:
    ~Worker() { Stop(); }
    void Prepare(const wchar_t* pair) {
        std::unique_lock<std::mutex> lock(mutex_,std::try_to_lock);
        if (lock && !process_) Start(pair);
    }
    bool Run(const std::string& request, std::string& response, const std::atomic<bool>& cancelled) {
        std::unique_lock<std::mutex> lock(mutex_, std::defer_lock);
        while (!lock.try_lock()) { if (cancelled) return false; Sleep(10); }
        if (cancelled) return false;
        if (process_ && WaitForSingleObject(process_, 0) != WAIT_TIMEOUT) Stop();
        if (!process_ && !Start()) return false;
        std::string line = request + "\n";
        DWORD count = 0;
        if (!WriteFile(input_, line.data(), static_cast<DWORD>(line.size()), &count, nullptr) || count != line.size()) { Stop(); return false; }
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(90);
        response.clear();
        while (!cancelled && std::chrono::steady_clock::now() < deadline) {
            DWORD available = 0;
            if (!PeekNamedPipe(output_, nullptr, 0, nullptr, &available, nullptr)) break;
            if (available) {
                char bytes[8192];
                if (!ReadFile(output_, bytes, (std::min)(available, static_cast<DWORD>(sizeof(bytes))), &count, nullptr)) break;
                response.append(bytes, count);
                if (response.size() > 2 * 1024 * 1024) break;
                if (response.find('\n') != std::string::npos) return true;
            } else if (WaitForSingleObject(process_, 10) != WAIT_TIMEOUT) break;
        }
        Stop(); return false;
    }
};
Worker& LocalWorker() { static Worker worker; return worker; }
}
void OfflineTranslation::PrepareForScreenshot(const std::wstring& source, const std::wstring& target) {
    if ((source==L"auto" || source==L"en") && target==L"zh-Hans") LocalWorker().Prepare(L" en zh");
    else if (source==L"zh-Hans" && target==L"en") LocalWorker().Prepare(L" zh en");
    else LocalWorker().Prepare(L"");
}
bool OfflineTranslation::Translate(const std::vector<std::wstring>& texts, const std::wstring& source, const std::wstring& target,
    std::vector<std::wstring>& translations, std::wstring& error, const std::atomic<bool>& cancelled) {
    using namespace winrt::Windows::Data::Json;
    translations.clear();
    try {
        JsonObject request;
        JsonArray input;
        for (const auto& text : texts) input.Append(JsonValue::CreateStringValue(text));
        request.SetNamedValue(L"texts", input);
        request.SetNamedValue(L"source", JsonValue::CreateStringValue(source == L"zh-Hans" ? L"zh" : source));
        request.SetNamedValue(L"target", JsonValue::CreateStringValue(target == L"zh-Hans" ? L"zh" : target));
        std::string response;
        if (!LocalWorker().Run(winrt::to_string(request.Stringify()), response, cancelled)) {
            error = cancelled ? L"已取消翻译。" : L"离线引擎未就绪或超时，请运行 setup-translation.ps1 安装本地模型。";
            return false;
        }
        auto result = JsonObject::Parse(winrt::to_hstring(response));
        if (result.HasKey(L"error")) { error = result.GetNamedString(L"error"); return false; }
        auto values = result.GetNamedArray(L"translations");
        if (values.Size() != texts.size()) throw std::runtime_error("count");
        for (const auto& value : values) {
            std::wstring text(value.GetString().c_str());
            if (text.find_first_not_of(L" \t\r\n") == text.npos) throw std::runtime_error("empty");
            translations.push_back(std::move(text));
        }
        return true;
    } catch (...) { error = L"离线模型返回无效结果，请检查本地模型。"; return false; }
}
