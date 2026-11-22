#pragma once
#include <Windows.h>
#include <string>
#include <vector>
namespace OcrService {
struct TextRegion { RECT bounds{}; std::wstring text; float confidence = 1; };
}
