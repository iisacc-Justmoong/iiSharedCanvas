#include <iiSharedCanvas>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string_view>

using namespace iiSharedCanvas;
namespace {
void require(bool value,const char* message) {if (!value) throw std::runtime_error(message);}

// The child contains a subtitle and no source media. Its frame grid must be
// addressable independently of a leaf video match or a native text backend.
TimelineProject fixture() {
    TimelineSequence root;root.id="root";root.timeBase={1,24};root.editingFrameRate={24,1};
    root.durationTicks=24;root.canvasExtent={4,4};
    TimelineVideoTrack parent;parent.properties.id="parent";
    TimelineVideoClip nested;nested.properties.id="nested";
    nested.properties.source=TimelineSequenceReference{"child",TimelineStreamKind::Video};
    nested.properties.timelineRange={0,12};nested.properties.sourceRange={0,24};nested.properties.playbackRate={2,1};
    parent.clips.push_back(nested);root.tracks.emplace_back(parent);
    TimelineSequence child;child.id="child";child.timeBase={1,24};child.editingFrameRate={24,1};
    child.durationTicks=24;child.canvasExtent={4,4};
    TimelineSubtitleTrack subtitles;subtitles.properties.id="subtitle";
    TimelineSubtitleClip caption;caption.properties.id="caption";caption.text="caption";
    caption.properties.source=TimelineGeneratedReference{"text",TimelineStreamKind::Subtitle,{1,24},{}};
    caption.properties.timelineRange={0,24};caption.properties.sourceRange={0,24};
    subtitles.clips.push_back(caption);child.tracks.emplace_back(subtitles);
    TimelineProject project;project.id="project";project.activeSequenceId="root";project.sequences={root,child};
    return project;
}

void nested_samples() {
    auto project=fixture();require(validateTimelineProject(project).ok(),"Invalid nested frame fixture");
    auto match=NestedSequenceFrameMatcher{}(project,"root","parent","nested",3);
    require(match.ok() && match.frames.size()==1 && match.frames[0].sequenceId=="child" &&
            match.frames[0].frameIndex==6 && !match.frames[0].interpolation,
            "A caption-only child frame was not resolved at double speed");
    auto leaves=SourceFrameMatcher{}(project,"root",3);
    require(leaves.ok() && leaves.matches.empty(),"The caption-only child unexpectedly contains media");
    require(NestedSequenceFrameMatcher{}(project,"root","parent","nested",12).frames.empty(),
            "An inactive nested clip contributed a frame");
    auto& clip=std::get<TimelineVideoTrack>(project.sequences[0].tracks[0]).clips[0];
    clip.properties.playbackRate={-2,1};
    match=NestedSequenceFrameMatcher{}(project,"root","parent","nested",0);
    require(match.ok() && match.frames.size()==1 && match.frames[0].frameIndex==23,
            "Reverse playback did not select the final child frame");
    clip.properties.playbackRate={1,2};clip.properties.timelineRange.duration=24;
    clip.properties.sourceRange.duration=12;clip.properties.videoSampling=TimelineVideoSampling::Blend;
    match=NestedSequenceFrameMatcher{}(project,"root","parent","nested",1);
    require(match.ok() && match.frames.size()==2 && match.frames[0].frameIndex==0 && match.frames[1].frameIndex==1 &&
            match.frames[0].interpolation && match.frames[1].interpolation &&
            !match.frames[0].interpolation->upper && match.frames[1].interpolation->upper &&
            match.frames[0].interpolation->sourcePosition.numerator==1 &&
            match.frames[0].interpolation->sourcePosition.denominator==2,
            "Interpolated child frames lost their exact sampling phase");
    require(!NestedSequenceFrameMatcher{}(project,"root","parent","nested",1,{},1).ok(),
            "Nested interpolation ignored its match budget");
    clip.properties.playbackRate={1,1};clip.properties.sourceRange.duration=8;
    clip.properties.loopMode=TimelineLoopMode::Repeat;clip.properties.videoSampling=TimelineVideoSampling::Previous;
    match=NestedSequenceFrameMatcher{}(project,"root","parent","nested",9);
    require(match.ok() && match.frames.size()==1 && match.frames[0].frameIndex==1,
            "Looping selected the wrong child frame");
}

void transition_handles() {
    auto project=fixture();auto& track=std::get<TimelineVideoTrack>(project.sequences[0].tracks[0]);
    auto left=track.clips[0];left.properties.id="left";left.properties.playbackRate={1,1};
    left.properties.timelineRange={0,5};left.properties.sourceRange={2,5};
    auto right=left;right.properties.id="right";right.properties.timelineRange={5,5};right.properties.sourceRange={7,5};
    track.clips={left,right};
    TimelineTransition transition;transition.id="cross";transition.typeId="builtin.cross-dissolve";
    transition.fromClipId="left";transition.toClipId="right";transition.timelineRange={4,2};
    transition.alignment=TimelineTransitionAlignment::CenteredOnCut;track.transitions.push_back(transition);
    require(validateTimelineProject(project).ok(),"Invalid nested transition fixture");
    const auto outgoing=NestedSequenceFrameMatcher{}(project,"root","parent","left",5,"cross");
    const auto incoming=NestedSequenceFrameMatcher{}(project,"root","parent","right",4,"cross");
    require(outgoing.ok() && outgoing.frames.size()==1 && outgoing.frames[0].frameIndex==7 &&
            incoming.ok() && incoming.frames.size()==1 && incoming.frames[0].frameIndex==6,
            "Nested transition handles did not use the child sequence extent");
    require(!NestedSequenceFrameMatcher{}(project,"root","parent","left",6,"cross").ok(),
            "A frame after the transition was accepted as a handle");
    require(!NestedSequenceFrameMatcher{}(project,"root","parent","right",4,"missing").ok(),
            "An unknown transition authorized a source handle");
}
} // namespace

int main(int argc,char** argv) try {
    if (argc==3 && std::string_view(argv[1])=="--fixture") {
        Document document;document.extent={4,4};document.sequenceProject=fixture();
        const auto bytes=encodeIisc(document);require(bytes.ok(),"Cannot encode nested sequence fixture");
        std::ofstream output(argv[2],std::ios::binary);
        output.write(reinterpret_cast<const char*>(bytes.bytes.data()),std::streamsize(bytes.bytes.size()));
        require(bool(output),"Cannot write nested sequence fixture");return 0;
    }
    nested_samples();transition_handles();std::cout<<"TIMELINE_NESTED_FRAME_MATCHING_OK\n";return 0;
} catch (const std::exception& error) {std::cerr<<error.what()<<'\n';return 1;}
