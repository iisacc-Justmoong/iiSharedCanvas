#include <Document/DocumentEditor.h>
#include <File/DocumentFile.h>
#include <iiFileProviderNative.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <new>
#include <vector>

// Measure allocations only during publication. The test owns its document and
// temporary file; neither video frames nor audio samples may be materialized as
// a side effect of changing a layer property and the model version.
namespace allocation {
thread_local bool enabled = false;
thread_local std::size_t largest = 0;
}

void *operator new(std::size_t count)
{
    if (allocation::enabled) allocation::largest = std::max(allocation::largest, count);
    if (auto *value = std::malloc(count ? count : 1)) return value;
    throw std::bad_alloc();
}
void *operator new[](std::size_t count) { return ::operator new(count); }
void operator delete(void *value) noexcept { std::free(value); }
void operator delete[](void *value) noexcept { std::free(value); }
void operator delete(void *value, std::size_t) noexcept { std::free(value); }
void operator delete[](void *value, std::size_t) noexcept { std::free(value); }

#define CHECK(value) do { if (!(value)) { std::cerr << __LINE__ << ": " #value "\n"; return 1; } } while (false)

int main()
{
    using namespace iiSharedCanvas;
    const std::filesystem::path parent(IISHAREDCANVAS_TEST_OUTPUT_DIR);
    std::filesystem::create_directories(parent);
    iiFileProvider::native::TemporaryDirectory temporary(parent);
    CHECK(temporary.isValid());

    Document original;
    original.formatVersion.minor = CurrentFormatMinor - 1;
    original.extent = {16, 16};
    original.assets.emplace_back(RasterAsset{"paint", makeRasterLayer(16, 16, 0xff123456)});
    original.layers.emplace_back(StaticBitmapLayer{{"layer", "Before"}, StaticSource{"paint"}});
    original.assets.emplace_back(VideoAsset{"video", {24, 1}, {makeRasterLayer(1024, 1024, 0xffabcdef)}});
    original.audioAssets.push_back(AudioAsset{"audio", 48000, 2, std::vector<std::int16_t>(1024 * 1024, 1234)});

    const auto path = (temporary.path() / "versioned-media.iisc").string();
    DocumentFile file;
    CHECK(file.create(path, original).ok());
    Document changed = *file.document();
    DocumentEditor editor(changed);
    CHECK(editor.setLayerName("layer", "After").changed);
    CHECK(changed.formatVersion.minor == CurrentFormatMinor);

    // The two source documents remain alive throughout publication. The
    // 1 MiB limit is below either media payload and permits ordinary metadata.
    const auto oldAuthor = file.document()->authorship;
    const auto oldVersion = file.document()->formatVersion;
    allocation::largest = 0;
    allocation::enabled = true;
    const auto upgrade = file.publishLayerProperties(changed, "layer", oldAuthor, oldVersion, file.revision());
    allocation::enabled = false;
    CHECK(upgrade.ok() && upgrade.changed && allocation::largest < 1024U * 1024);
    CHECK(file.lastWriteStatistics().payloadBytesWritten < 1024U * 1024);
    file.close();
    CHECK(file.open(path).ok() && file.document()->formatVersion.minor == CurrentFormatMinor);
    CHECK(layerProperties(*findLayer(*file.document(), "layer")).name == "After");
    const auto *upgradedVideo = findVideoAsset(*file.document(), "video");
    CHECK(upgradedVideo && !upgradedVideo->frames.empty() &&
          upgradedVideo->frames.front().pixels.back() == 0xffabcdef);
    CHECK(!file.document()->audioAssets.empty() && file.document()->audioAssets.front().samples.back() == 1234);

    const auto newAuthor = file.document()->authorship;
    const auto newVersion = file.document()->formatVersion;
    allocation::largest = 0;
    allocation::enabled = true;
    const auto downgrade = file.publishLayerProperties(original, "layer", newAuthor, newVersion, file.revision());
    allocation::enabled = false;
    CHECK(downgrade.ok() && downgrade.changed && allocation::largest < 1024U * 1024);
    CHECK(file.lastWriteStatistics().payloadBytesWritten < 1024U * 1024);
    file.close();
    CHECK(file.open(path).ok() && file.document()->formatVersion.minor == CurrentFormatMinor - 1);
    CHECK(layerProperties(*findLayer(*file.document(), "layer")).name == "Before");
    const auto *downgradedVideo = findVideoAsset(*file.document(), "video");
    CHECK(downgradedVideo && !downgradedVideo->frames.empty() &&
          downgradedVideo->frames.front().pixels.back() == 0xffabcdef);
    CHECK(!file.document()->audioAssets.empty() && file.document()->audioAssets.front().samples.back() == 1234);
    std::cout << "LAYER_VERSION_MEDIA_PRESERVATION_OK\n";
}
