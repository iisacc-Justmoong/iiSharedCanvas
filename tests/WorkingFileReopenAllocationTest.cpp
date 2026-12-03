#include <Document/DocumentEditor.h>
#include <File/DocumentFile.h>
#include <iiFileProviderNative.h>

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <limits>
#include <new>
#include <string>

// Injection is limited to the calling thread and one allocation, so error
// reporting itself can still allocate after the simulated failure.
namespace allocation {
thread_local bool enabled = false;
thread_local bool injected = false;
thread_local std::size_t calls = 0;
thread_local std::size_t matchSize = 0, matches = 0;
thread_local std::size_t failMatch = std::numeric_limits<std::size_t>::max();
thread_local std::size_t sizes[2048] = {};
}
void *operator new(std::size_t size)
{
    if (allocation::enabled) {
        if (allocation::calls < 2048) allocation::sizes[allocation::calls] = size;
        ++allocation::calls;
        if (size == allocation::matchSize && allocation::matches++ == allocation::failMatch) {
            allocation::enabled = false;
            allocation::injected = true;
            throw std::bad_alloc();
        }
    }
    if (void *memory = std::malloc(size ? size : 1)) return memory;
    throw std::bad_alloc();
}
void *operator new[](std::size_t size) { return ::operator new(size); }
void operator delete(void *memory) noexcept { std::free(memory); }
void operator delete[](void *memory) noexcept { std::free(memory); }
void operator delete(void *memory, std::size_t) noexcept { std::free(memory); }
void operator delete[](void *memory, std::size_t) noexcept { std::free(memory); }

#define CHECK(condition) do { if (!(condition)) { \
    std::cerr << __LINE__ << ": " #condition "\n"; return 1; \
} } while (false)

int main()
{
    using namespace iiSharedCanvas;
    const std::filesystem::path parent(IISHAREDCANVAS_TEST_OUTPUT_DIR);
    std::filesystem::create_directories(parent);
    iiFileProvider::native::TemporaryDirectory temporary(parent);
    CHECK(temporary.isValid());
    const auto originalPath = (temporary.path() / "old.iisc").string();
    const auto replacementPath = (temporary.path() / (std::string(180, 'n') + ".iisc")).string();

    Document document;
    document.extent = {4, 4};
    document.assets.emplace_back(RasterAsset{"paint", makeRasterLayer(4, 4, 0xff123456)});
    document.layers.emplace_back(StaticBitmapLayer{{"layer", "Original"}, StaticSource{"paint"}});
    DocumentFile writer;
    CHECK(writer.create(originalPath, document).ok());
    Document replacement = document;
    layerProperties(replacement.layers.front()).name = "Replacement";
    DocumentFile replacementWriter;
    CHECK(replacementWriter.create(replacementPath, replacement).ok());
    replacementWriter.close();

    DocumentFile probe, failing, createProbe, createFailing;
    CHECK(probe.open(originalPath).ok() && failing.open(originalPath).ok() &&
          createProbe.open(originalPath).ok() && createFailing.open(originalPath).ok());
    const auto acknowledged = encodeIisc(*failing.document()).bytes;
    DocumentEditor update(writer), probeEditor(probe), failingEditor(failing),
                   createProbeEditor(createProbe), createFailingEditor(createFailing);
    CHECK(update.setLayerName("layer", "External").changed);
    CHECK(!probeEditor.setLayerName("layer", "Probe").ok());
    CHECK(!failingEditor.setLayerName("layer", "Failing").ok());
    CHECK(!createProbeEditor.setLayerName("layer", "Create probe").ok());
    CHECK(!createFailingEditor.setLayerName("layer", "Create failing").ok());
    CHECK(!probe.isOpen() && !failing.isOpen() && !createProbe.isOpen() && !createFailing.isOpen());

    // Count a successful replacement from the same invalidated state. The
    // longer path forces publication to allocate if it is copied too late.
    allocation::calls = 0;
    allocation::enabled = true;
    const auto accepted = probe.open(replacementPath);
    allocation::enabled = false;
    const auto calls = allocation::calls;
    CHECK(accepted.ok() && calls > 0 && calls <= 2048);
    allocation::matchSize = allocation::sizes[calls - 1];
    std::size_t matches = 0;
    for (std::size_t i = 0; i < calls; ++i)
        if (allocation::sizes[i] == allocation::matchSize) ++matches;
    CHECK(matches > 0);
    allocation::calls = allocation::matches = 0;
    allocation::failMatch = matches - 1;
    allocation::enabled = true;
    const auto rejected = failing.open(replacementPath);
    allocation::enabled = false;
    allocation::failMatch = std::numeric_limits<std::size_t>::max();
    std::cout << "REOPEN_ALLOCATION probe=" << calls << " replay=" << allocation::calls
              << " matches=" << allocation::matches << '/' << matches
              << " injected=" << allocation::injected << " accepted=" << rejected.ok() << '\n';
    CHECK(allocation::injected && !rejected.ok());
    CHECK(!failing.isOpen() && failing.filePath() == originalPath);
    CHECK(failing.lastAcknowledgedDocument() &&
          encodeIisc(*failing.lastAcknowledgedDocument()).bytes == acknowledged);
    CHECK(layerProperties(*findLayer(*probe.document(), "layer")).name == "Replacement");

    // A create failure must likewise leave the detached owner intact and
    // remove any file it created before reporting the failure.
    const auto createPath = (temporary.path() / (std::string(179, 'p') + "1.iisc")).string();
    const auto failedPath = (temporary.path() / (std::string(179, 'q') + "2.iisc")).string();
    allocation::calls = allocation::matches = 0;
    allocation::matchSize = 0;
    allocation::enabled = true;
    const auto created = createProbe.create(createPath, replacement);
    allocation::enabled = false;
    const auto createCalls = allocation::calls;
    CHECK(created.ok() && createCalls > 0 && createCalls <= 2048);
    // Exercise a late path-sized allocation, rather than notification-queue
    // allocations that are allowed to fail without failing the transaction.
    auto createPoint = createCalls;
    for (auto i = createCalls > 16 ? createCalls - 16 : 0; i < createCalls; ++i) {
        if (allocation::sizes[i] >= createPath.size() + 1) { createPoint = i; break; }
    }
    if (createPoint == createCalls) createPoint = createCalls - 1;
    allocation::matchSize = allocation::sizes[createPoint];
    matches = 0;
    for (std::size_t i = 0; i <= createPoint; ++i)
        if (allocation::sizes[i] == allocation::matchSize) ++matches;
    CHECK(matches > 0);
    allocation::calls = allocation::matches = 0;
    allocation::injected = false;
    allocation::failMatch = matches - 1;
    allocation::enabled = true;
    const auto createRejected = createFailing.create(failedPath, replacement);
    allocation::enabled = false;
    allocation::failMatch = std::numeric_limits<std::size_t>::max();
    std::cout << "CREATE_ALLOCATION probe=" << createCalls << " replay=" << allocation::calls
              << " matches=" << allocation::matches << '/' << matches
              << " injected=" << allocation::injected << " accepted=" << createRejected.ok() << '\n';
    CHECK(allocation::injected);
    if (createRejected.ok()) {
        // A best-effort notification may absorb an allocation failure after
        // publication; the successful document and file must then agree.
        CHECK(createFailing.isOpen() && createFailing.filePath() == failedPath &&
              encodeIisc(*createFailing.document()).bytes == encodeIisc(replacement).bytes &&
              std::filesystem::exists(failedPath));
    } else {
        CHECK(!createFailing.isOpen() && createFailing.filePath() == originalPath);
        CHECK(createFailing.lastAcknowledgedDocument() &&
              encodeIisc(*createFailing.lastAcknowledgedDocument()).bytes == acknowledged);
        CHECK(!std::filesystem::exists(failedPath));
    }

    // A rejected create at an already-existing path must never remove the
    // other owner's file, even though rollback also cleans newly created files.
    Document onDiskBefore, onDiskAfter;
    CHECK(DocumentFile::readSnapshot(originalPath, onDiskBefore).ok());
    CHECK(!failing.create(originalPath, replacement).ok());
    CHECK(!failing.isOpen() && failing.lastAcknowledgedDocument() &&
          encodeIisc(*failing.lastAcknowledgedDocument()).bytes == acknowledged);
    CHECK(DocumentFile::readSnapshot(originalPath, onDiskAfter).ok() &&
          encodeIisc(onDiskAfter).bytes == encodeIisc(onDiskBefore).bytes);
    return 0;
}
