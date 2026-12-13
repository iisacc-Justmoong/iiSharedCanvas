# Processing and presentation components

The SDK exports separate CMake components:

- Component: Core; Target: `iiSharedCanvas::Core`; Responsibilities: Document values, edits, validation, codecs, persistence, processing, and CPU rendering
- Component: Quick; Target: `iiSharedCanvas::Quick`; Responsibilities: Qt Quick items and their asynchronous presentation adapter; depends on Core

The existing `iiSharedCanvas::iiSharedCanvas` library combines the components
available in the installation. Existing source consumers keep their full
presentation surface. Backend consumers request `COMPONENTS Core` and include
`iiSharedCanvasCore.h` or specific headers. Core does not discover or link Qt
Quick or QML. The four command-line tools also link Core only.

The existing CanvasItem rendering test keeps its QML construction fixture in
`tests/Legacy/CanvasItemQmlFixture.qml`; its other presentation and rendering
checks remain in the same test. This isolation does not migrate the Quick
component itself to LVUI.

The CanvasItem test now creates its private resource output directory before
its first file operation. A clean macOS Quick-enabled build and the offscreen
CanvasItem test passed on 2026-11-15.

```cmake
find_package(iiSharedCanvas CONFIG REQUIRED COMPONENTS Core)
target_link_libraries(worker PRIVATE iiSharedCanvas::Core)
```

`IISHAREDCANVAS_BUILD_QUICK=OFF` produces a backend-only installation. Core still
uses Qt Core for the existing file/authorship adapters and Qt Gui for raster,
vector, font, and PDF codecs. This boundary removes presentation dependencies;
it does not claim that those remaining codecs have been converted to native
standard C++. Implementations live in the additional Core and Quick libraries.
The legacy macOS dylib re-exports both libraries to preserve existing public
symbol lookup. New source consumers retain the old complete CMake target;
backend consumers explicitly select Core. Prebuilt binaries on other platforms
must be relinked for the split package; their binary compatibility is unverified.

`Core`와 `Quick`의 설치 패키지는 `SameMinorVersion`을 사용한다. 최소 버전 `0.35.39`는 `0.35.41`을 허용하며 `0.35.38`과 다른 메이저·마이너를 거부한다.
같은 메이저·마이너의 패치는 바이너리 ABI를 유지한다. 같은 프로세스의 소비자는 한 패키지의 헤더와 라이브러리를 사용하며, `EXACT`를 명시하면 요청한 버전을 요구한다.
독립 Core 소비자는 QML·Quick 탐색을 끄고 IISC 문서와 메타데이터를 왕복하며 복원한 픽셀을 렌더링한다.
IISC 편집 코덱의 내부 이름은 Qt 키워드 매크로와 구분한다. `install.sh`는 새 설치 경로의 라이브러리와 CMake 설정으로 소비자를 검증한다.

시간 매핑의 정확한 유리수 연산은 Core와 네이티브 구성 모두 저장소에 고정된
Boost.Multiprecision 독립형 헤더를 내부적으로 사용한다. 경로와 컴파일 정의는
소비자에게 전파하지 않으며, 두 패키지 모두 해당 원본 라이선스를 설치한다.
타임라인의 변경 가능·상수 클립 뷰 함수는 공유 라이브러리 소비자에게 동일한
공개 연결을 제공하며 각 뷰의 종류와 원본 속성 참조를 회귀 검사한다. Windows
헤더 검사에서는 MSVC DLL 연결 불일치 경고를 오류로 취급한다.
Windows 공유 구성의 기존 호환 대상은 가져오기 라이브러리를 함께 생성해 Core와
Quick을 사용하는 기존 CMake 소비자가 링크할 수 있도록 한다.
공개 문서 헤더가 Windows 호출자의 `min`·`max` 매크로를 보존하도록 Qt 기반 파일
제공자 헤더를 포함하는 경계에서 저장·복원하며, 실제 매크로 동작도 검사한다.

macOS에서 Core 설치 경로가 컴파일러의 암묵적 라이브러리 경로에 포함되면
Core 대상은 실행 시에도 같은 라이브러리를 찾을 수 있도록 런타임 검색 경로를
전달한다. `tests/core_runtime_path`는 이 조건에서 설치된 Core 설정을 검증한다.
검사할 스테이징 경로를 `IISHAREDCANVAS_TEST_PACKAGE_PREFIX`로 지정하면
`iiSharedCanvas.InstalledCoreRuntimePath` CTest가 이 소비자 구성을 검사한다.

Windows의 열린 SQLite 작업 파일은 상위 폴더 이동이 거부되므로, 비트맵 이력의 쓰기 실패 검사는 별도 연결의 쓰기 트랜잭션으로 실제 경합을 일으킨다. 실패 후 메모리 상태·이력 커서·재개방한 파일이 이전 상태인지 확인한다. 다른 플랫폼의 이동된 파일 검사는 그대로 유지한다.
