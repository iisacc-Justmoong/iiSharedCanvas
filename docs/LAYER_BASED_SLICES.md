# 레이어 기반 슬라이스 명세

상태: SDK의 슬라이스 참조·저장·Undo/Redo와 자동 구획 계산을 구현했다. 애플리케이션의 메뉴, 화면 표시, 레이어 경계 계산 및 스냅 연결은 아직 구현하지 않았다. macOS 전체 회귀 158개와 독립 설치 소비자의 C++·Python 검사를 통과했다.

레이어 기반 슬라이스는 문서가 소유하는 안정적인 식별자와 대상 레이어의 식별자를 가진다. 슬라이스는 레이어의 복사본이나 픽셀이 아니다. 대상 콘텐츠의 문서 좌표 경계를 계산할 때마다 현재 레이어의 콘텐츠와 변형을 사용하므로 레이어를 이동하거나 편집하면 경계도 변경된다. 한 문서에서 같은 레이어를 중복으로 참조하는 레이어 기반 슬라이스는 만들지 않는다. 빈 콘텐츠나 안전하게 계산할 수 없는 경계는 명시적으로 보고하며 임의의 사각형을 꾸며내지 않는다.

슬라이스를 삭제해도 레이어와 픽셀은 보존한다. 레이어를 삭제하면 해당 슬라이스도 원자적으로 삭제하고 실행 취소에서는 둘을 함께 복원한다. ID 변경, 그룹 이동과 변형은 해당 참조를 유지한다. 없는 레이어, 중복 ID 또는 중복 대상은 거부한다. 정규 문서 저장과 작업 파일의 왕복, 이전 문서 호환성 및 Undo/Redo를 보장하고, 오래된 리더가 새로운 데이터를 조용히 버리지 않도록 형식 버전을 검사한다.

유한 문서에서는 명시적 슬라이스 외의 빈 공간을 자동 슬라이스로 계산한다. 자동 슬라이스는 파생 값이며 직접 삭제하거나 저장하지 않는다. 모든 명시적 슬라이스를 지우면 문서 전체를 덮는 자동 슬라이스가 남는다. 명시적 경계가 겹치거나 문서를 벗어나는 경우의 구획은 결정적이어야 하며, 메모리와 계산량은 호출자가 지정한 예산을 지킨다. 무한 캔버스에서는 명시적으로 지정된 유한 영역이 없으면 자동 구획을 요청할 수 없다.

보기의 슬라이스 표시와 잠금, 스냅은 문서 데이터와 분리한다. 잠금은 슬라이스의 직접 조작을 막고 레이어 자체의 편집을 막지 않는다. 캔버스 미리보기와 스냅은 같은 경계 계산 결과를 사용한다. 메뉴에서 New Layer-Based Slice, Clear Slices 및 Lock Slices를 연결할 때는 실제 선택, 활성 문서, Undo와 실패 결과를 반영한다. 설정 화면을 요구하는 슬라이스 편집과 내보내기 화면은 이 명세가 구현을 주장하지 않는다.

공개 C++ API와 Python API는 입력 소유권, 계산 예산 및 실패를 명시한다. 파일·화면·전역 상태에는 암묵적으로 접근하지 않는다. 문서 소유자가 스냅샷의 수명, 스레드 순서와 결과의 게시를 통제한다. 자동 검사는 레이어 이동 및 편집, 슬라이스와 레이어의 독립 삭제, 저장 왕복, 이전 문서, 잘못된 참조, 예산 초과와 Undo/Redo를 포함한다.

동작 기준: [Adobe 슬라이스 생성](https://helpx.adobe.com/photoshop/desktop/save-and-export/save-files/create-slices-in-photoshop.html), [슬라이스 관리](https://helpx.adobe.com/photoshop/desktop/save-and-export/save-files/manage-slices-in-photoshop.html), [스냅](https://helpx.adobe.com/photoshop/desktop/create-masks/layer-masks/position-elements-with-snapping.html).

`SelectionLayerRelations::slices`는 참조를 보유하고 `DocumentHistory::setSelectionLayerRelations`는 이를 한 이력 항목으로 적용한다. `LayerSliceLayout::execute`는 명시된 유한 문서와 점유 사각형에서 자동 구획을 계산한다. Python은 `CanvasDocument.add_layer_slice`, `remove_layer_slice`, `clear_layer_slices`, `relationships`와 독립 함수 `slice_auto_layout`을 제공한다. 레이어에서 경계를 측정하는 일과 결과를 창에 표시하는 일은 호출자의 책임이다.

PSD 인코더는 슬라이스를 보존할 수 없어 해당 문서를 거부한다. 타임라인 교환은 `source.iisc`에 슬라이스를 보존하고 교환 타임라인에 표현되지 않는다는 경고를 반환한다. SDK 0.42.0은 기존 설치를 보존하며 버전별 경로에 설치했다. Windows와 Linux는 SDK와 검사 바이너리의 교차 컴파일·링크를 확인했으며 대상 운영체제에서 실행한 결과는 아니다.
