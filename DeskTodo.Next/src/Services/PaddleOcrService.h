#pragma once
#include <Windows.h>
#include <string>
#include "OcrTypes.h"

namespace PaddleOcrService {
// Uses only the libraries and models shipped in the executable's ocr directory.
// No screenshot or recognized text is sent over the network.
bool RecognizeBitmap(HBITMAP bitmap, std::wstring& text, std::wstring& error);
bool RecognizeRegions(HBITMAP bitmap, std::wstring& text, std::wstring& error,
                     std::vector<OcrService::TextRegion>& regions);
}
