#include <iiSharedCanvas.h>
#include <iostream>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

// Produce an in-memory IISC fixture on stdout; no application or native window
// is launched and the fixture is never written to a user document.
int main()
{
    using namespace iiSharedCanvas;
    Document document;
    document.extent={1,1};
    document.timeline={{48,1},8};
    document.formatVersion.minor=30;
    document.assets.emplace_back(RasterAsset{"back",makeRasterLayer(1,1,0xff000000U)});
    document.assets.emplace_back(VideoAsset{"movie",{24,1},{makeRasterLayer(1,1,0xffff0000U),
        makeRasterLayer(1,1,0xff00ff00U),makeRasterLayer(1,1,0xff0000ffU)}});
    document.layers.emplace_back(StaticBitmapLayer{{"back-layer","Background"},StaticSource{"back"}});
    VideoLayer video{{"video","Video"},StaticSource{"movie"}};
    video.properties.frameRange=LayerFrameRange{2,7};
    document.layers.emplace_back(std::move(video));
    const auto encoded=encodeIisc(document);
    if (!encoded.ok()) return 1;
#ifdef _WIN32
    if (_setmode(_fileno(stdout),_O_BINARY)==-1) return 1;
#endif
    std::cout.write(reinterpret_cast<const char *>(encoded.bytes.data()),
                    static_cast<std::streamsize>(encoded.bytes.size()));
    return std::cout ? 0 : 1;
}
