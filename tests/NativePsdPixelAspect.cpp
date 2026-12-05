#include <iiSharedCanvasNative.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>

using namespace iiSharedCanvas;
namespace {
void check(bool condition,const char* message) { if(!condition) throw std::runtime_error(message); }
std::uint32_t read32(const std::vector<std::uint8_t>& b,std::size_t offset) {
    return (std::uint32_t(b[offset])<<24)|(std::uint32_t(b[offset+1])<<16)|
           (std::uint32_t(b[offset+2])<<8)|b[offset+3];
}
void write32(std::vector<std::uint8_t>& b,std::size_t offset,std::uint32_t value) {
    for (int i=0;i<4;++i) b[offset+i]=std::uint8_t(value>>(24-8*i));
}
std::size_t aspect_offset(const std::vector<std::uint8_t>& b) {
    constexpr std::array<std::uint8_t,8> tag{'8','B','I','M',0x04,0x28,0,0};
    const auto it=std::search(b.begin(),b.end(),tag.begin(),tag.end());
    check(it!=b.end() && std::distance(it,b.end())>=24,"PSD aspect resource is missing");
    return std::size_t(std::distance(b.begin(),it));
}
void put_double_bits(std::vector<std::uint8_t>& b,std::uint64_t value) {
    const auto offset=aspect_offset(b)+16;
    for(int i=0;i<8;++i)b[offset+i]=std::uint8_t(value>>(56-8*i));
}
}
int main() try {
    Document doc;doc.extent={4,3};
    auto pixels=makeRasterLayer(4,3,0);pixels.pixels[0]=0x7f123456U;pixels.pixels[1]=0xffabcdefU;
    doc.assets.emplace_back(RasterAsset{"source",pixels});
    doc.layers.emplace_back(StaticBitmapLayer{{"layer","Layer"},StaticSource{"source"}});
    for (const auto ratio:std::array{DocumentPixelAspectRatio{1,1},DocumentPixelAspectRatio{2,1},
                                     DocumentPixelAspectRatio{10,11},DocumentPixelAspectRatio{32,27},
                                     DocumentPixelAspectRatio{1000001,1000000},
                                     DocumentPixelAspectRatio{1,std::numeric_limits<std::uint32_t>::max()},
                                     DocumentPixelAspectRatio{std::numeric_limits<std::uint32_t>::max(),1}}) {
        doc.pixelAspectRatio=ratio;
        const auto encoded=encodePsd(doc);check(encoded.ok(),"PSD aspect fixture could not be encoded");
        const auto decoded=decodeLayeredDocument(encoded.bytes);
        if (!decoded.ok()) throw std::runtime_error("PSD ratio was rejected: "+decoded.result.message);
        check(decoded.document.pixelAspectRatio==ratio,"PSD pixel aspect ratio was not restored");
        check(decoded.document.layers.size()==1 && renderFrame(decoded.document,0).pixels.pixels==pixels.pixels,
              "PSD ratio import changed layer pixels");
    }
    doc.pixelAspectRatio={2,1};
    const auto good=encodePsd(doc);check(good.ok(),"cannot encode malformed-input fixture");
    for (const auto bits:std::array<std::uint64_t,5>{0ULL,0xbff0000000000000ULL,0x7ff0000000000000ULL,
                                                   0x7ff8000000000000ULL,0x0000000000000001ULL}) {
        auto input=good.bytes;put_double_bits(input,bits);
        const auto result=decodeLayeredDocument(input);
        check(!result.ok() && result.document.layers.empty(),"invalid PSD ratio produced a partial document");
    }
    auto badVersion=good.bytes;write32(badVersion,aspect_offset(badVersion)+12,3);
    check(!decodeLayeredDocument(badVersion).ok(),"unknown PSD ratio version was accepted");
    auto versionOne=good.bytes;write32(versionOne,aspect_offset(versionOne)+12,1);
    const auto versionOneResult=decodeLayeredDocument(versionOne);
    check(versionOneResult.ok() && versionOneResult.document.pixelAspectRatio==DocumentPixelAspectRatio{2,1},
          "PSD version 1 aspect resource was not preserved");
    auto truncated=good.bytes;write32(truncated,aspect_offset(truncated)+8,11);
    check(!decodeLayeredDocument(truncated).ok(),"truncated PSD aspect resource was accepted");
    auto duplicate=good.bytes;const auto offset=aspect_offset(duplicate);
    const std::vector<std::uint8_t> resource(duplicate.begin()+offset,duplicate.begin()+offset+24);
    const auto length=read32(duplicate,30);const auto end=std::size_t(34)+length;
    check(end<=duplicate.size(),"invalid test resource section");
    duplicate.insert(duplicate.begin()+end,resource.begin(),resource.end());write32(duplicate,30,length+24);
    check(!decodeLayeredDocument(duplicate).ok(),"duplicate PSD aspect resources were accepted");
    std::cout<<"PSD_PIXEL_ASPECT_OK\n";return 0;
} catch(const std::exception& error) {std::cerr<<error.what()<<'\n';return 1;}
