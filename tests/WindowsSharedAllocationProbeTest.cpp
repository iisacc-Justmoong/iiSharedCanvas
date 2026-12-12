#include <iiSharedCanvasNative.h>

#define WIN32_LEAN_AND_MEAN
#define NOGDI
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <iterator>
#include <new>

namespace {
thread_local bool observing = false;
thread_local bool reject = false;
thread_local bool rejected = false;
thread_local std::size_t calls = 0;
}

void *operator new(std::size_t size) {
    if (observing) ++calls;
    if (reject) {
        reject = false;
        rejected = true;
        throw std::bad_alloc();
    }
    if (auto *pointer = std::malloc(size ? size : 1)) return pointer;
    throw std::bad_alloc();
}
void *operator new[](std::size_t size) { return ::operator new(size); }
void operator delete(void *pointer) noexcept { std::free(pointer); }
void operator delete[](void *pointer) noexcept { std::free(pointer); }
void operator delete(void *pointer, std::size_t) noexcept { std::free(pointer); }
void operator delete[](void *pointer, std::size_t) noexcept { std::free(pointer); }

int main() {
    using namespace iiSharedCanvas;
    wchar_t loaded[32768]{}, expected[32768]{};
    const auto module = GetModuleHandleW(L"iiSharedCanvasNative.dll");
    if (!module || !GetModuleFileNameW(module, loaded, static_cast<DWORD>(std::size(loaded)))) {
        std::cerr << "Canvas test DLL was not loaded\n";
        return 1;
    }
    const auto expectedLength = GetEnvironmentVariableW(
        L"IISC_EXPECTED_CANVAS_DLL", expected, static_cast<DWORD>(std::size(expected)));
    std::error_code error;
    if (!expectedLength || expectedLength >= std::size(expected) ||
        !std::filesystem::equivalent(loaded, expected, error) || error) {
        std::cerr << "Canvas test DLL differs from the selected build or installed package\n";
        return 1;
    }
    std::wcout << L"WINDOWS_SHARED_ALLOCATOR_DLL=" << loaded << L'\n';
    observing = true;
    auto layer = makeRasterLayer(16, 16, 0xff112233U);
    observing = false;
    if (calls == 0 || layer.pixels.size() != 256) {
        std::cerr << "Paint library allocations were not observed\n";
        return 1;
    }

    reject = true;
    bool caught = false;
    try { (void)makeRasterLayer(16, 16); }
    catch (const std::bad_alloc &) { caught = true; }
    if (!rejected || !caught) {
        std::cerr << "Paint library allocation failure was not propagated\n";
        return 1;
    }

    Document document;
    document.extent = {16, 16};
    document.assets.emplace_back(RasterAsset{"paint", std::move(layer)});
    document.layers.emplace_back(StaticBitmapLayer{{"layer", "Paint"}, StaticSource{"paint"}});
    calls = 0;
    observing = true;
    const auto encoded = encodeIisc(document);
    observing = false;
    if (!encoded.ok() || encoded.bytes.empty() || calls == 0) {
        std::cerr << "Canvas library allocations were not observed\n";
        return 1;
    }
    std::cout << "WINDOWS_SHARED_ALLOCATOR canvas_allocations=" << calls << '\n';
    return 0;
}
