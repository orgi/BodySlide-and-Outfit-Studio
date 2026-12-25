cmake_minimum_required(VERSION 3.11)

project(BSOS)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED True)

find_package(wxWidgets REQUIRED gl core base net xrc adv qa html propgrid)
find_package(OpenGL REQUIRED)
find_package(GLEW REQUIRED)
include(src/fsmp/fsmp.cmake)
include(src/cbpc/cbpc.cmake)
set(fbxsdk_dir ../fbxsdk)
find_library(fbxsdk fbxsdk PATHS ${fbxsdk_dir}/lib/release)

set(commonsources
	lib/FSEngine/FSBSA.cpp
	lib/FSEngine/FSEngine.cpp
	lib/FSEngine/FSManager.cpp
	lib/gli/glm/detail/glm.cpp
	lib/LZ4F/lz4.c
	lib/LZ4F/lz4frame.c
	lib/LZ4F/lz4hc.c
	lib/LZ4F/xxhash.c
	lib/nifly/src/Animation.cpp
	lib/nifly/src/BasicTypes.cpp
	lib/nifly/src/bhk.cpp
	lib/nifly/src/ExtraData.cpp
	lib/nifly/src/Factory.cpp
	lib/nifly/src/Geometry.cpp
	lib/nifly/src/NifFile.cpp
	lib/nifly/src/NifUtil.cpp
	lib/nifly/src/Nodes.cpp
	lib/nifly/src/Object3d.cpp
	lib/nifly/src/Objects.cpp
	lib/nifly/src/Particles.cpp
	lib/nifly/src/Shaders.cpp
	lib/nifly/src/Skin.cpp
	lib/SOIL2/wfETC.c
	lib/SOIL2/image_DXT.c
	lib/SOIL2/image_helper.c
	lib/SOIL2/SOIL2.c
	lib/TinyXML-2/tinyxml2.cpp
	src/components/Anim.cpp
	src/components/Automorph.cpp
	src/components/DiffData.cpp
	src/components/Mesh.cpp
	src/components/NormalGenLayers.cpp
	src/components/SliderCategories.cpp
	src/components/SliderData.cpp
	src/components/SliderGroup.cpp
	src/components/SliderManager.cpp
	src/components/SliderPresets.cpp
	src/components/SliderSet.cpp
	src/files/MaterialFile.cpp
	src/files/ResourceLoader.cpp
	src/files/TriFile.cpp
	src/files/ESPWriter.cpp
	src/files/ESPReader.cpp
	src/files/ESPEditor.cpp
	src/program/GroupManager.cpp
	src/program/PresetSaveDialog.cpp
	src/render/GLExtensions.cpp
	src/render/GLMaterial.cpp
	src/render/GLOffscreenBuffer.cpp
	src/render/GLShader.cpp
	src/render/GLSurface.cpp
	src/render/GLCanvas.cpp
	src/render/GLDialog.cpp
	src/ui/wxStateButton.cpp
	src/ui/wxSliderPanel.cpp
	src/utils/AABBTree.cpp
	src/utils/ConfigurationManager.cpp
	src/utils/Log.cpp
	src/utils/PlatformUtil.cpp
	src/utils/StringStuff.cpp
	)
set(OSsources
	${commonsources}
	src/components/PoseData.cpp
	src/components/RefTemplates.cpp
	src/components/TweakBrush.cpp
	src/components/UndoHistory.cpp
	src/components/WeightNorm.cpp
	src/files/FBXWrangler.cpp
	src/files/ObjFile.cpp
	src/files/SFMorphFile.cpp
	src/ui/wxBrushSettingsPopup.cpp
	src/program/EditUV.cpp
	src/program/FBXImportDialog.cpp
	src/program/ObjImportDialog.cpp
	src/program/OutfitProject.cpp
	src/program/OutfitStudio.cpp
	src/program/ShapeProperties.cpp
	src/program/ConvertBodyReferenceDialog.cpp
	src/program/SliderDataImportDialog.cpp
	)
set(BSsources
	${commonsources}
	src/files/wxDDSImage.cpp
	src/components/ActorAnimation.cpp
	src/components/BuildSelection.cpp
	src/components/CommunityShaders.cpp
	src/components/GameSky.cpp
	src/components/LeveledListData.cpp
	src/components/LeveledListEdit.cpp
	src/components/PlacementPlan.cpp
	src/components/PlanOrder.cpp
	src/components/PlanOutfit.cpp
	src/components/WornPartitions.cpp
	src/files/HkxFile.cpp
	src/program/BodySlideApp.cpp
	src/program/NormalsGenDialog.cpp
	src/program/PreviewWindow.cpp
	src/program/LeveledListPreviewer.cpp
	src/program/NpcSkinDialog.cpp
	src/render/ContactShadows.cpp
	src/render/GameLighting.cpp
	src/ui/wxNormalsGenDlg.cpp
	)

set(LLsources
	${commonsources}
	src/files/wxDDSImage.cpp
	src/files/HkxFile.cpp
	src/components/ActorAnimation.cpp
	src/components/CommunityShaders.cpp
	src/components/GameSky.cpp
	src/components/LeveledListData.cpp
	src/components/LeveledListEdit.cpp
	src/components/PlacementPlan.cpp
	src/components/PlanOrder.cpp
	src/components/PlanOutfit.cpp
	src/components/WornPartitions.cpp
	src/program/LeveledListApp.cpp
	src/program/LeveledListPreviewer.cpp
	src/program/NpcSkinDialog.cpp
	src/render/ContactShadows.cpp
	src/render/GameLighting.cpp
	)

add_executable(OutfitStudio ${OSsources})
add_executable(BodySlide ${BSsources})
add_executable(LeveledListViewer ${LLsources})

target_compile_definitions(OutfitStudio PRIVATE USE_FBXSDK)

include(${wxWidgets_USE_FILE})
target_include_directories(OutfitStudio SYSTEM PRIVATE
	${fbxsdk_dir}/include
	/usr/include/wine/windows
	)
target_include_directories(BodySlide SYSTEM PRIVATE
	/usr/include/wine/windows
	)
target_include_directories(LeveledListViewer SYSTEM PRIVATE
	/usr/include/wine/windows
	)
target_include_directories(OutfitStudio PUBLIC
	lib/gli
	lib/nifly/include
	lib/nifly/external
	lib/TinyXML-2
	)
target_include_directories(BodySlide PUBLIC
	lib/gli
	lib/nifly/include
	lib/nifly/external
	lib/TinyXML-2
	)
target_include_directories(LeveledListViewer PUBLIC
	lib/gli
	lib/nifly/include
	lib/nifly/external
	lib/TinyXML-2
	)

target_link_libraries(OutfitStudio
	${wxWidgets_LIBRARIES}
	${OPENGL_LIBRARIES}
	${GLEW_LIBRARIES}
	${fbxsdk}
	xml2
	z)

target_link_libraries(BodySlide
	${wxWidgets_LIBRARIES}
	${OPENGL_LIBRARIES}
	${GLEW_LIBRARIES}
	fsmp
	cbpc
	xml2
	z)

target_link_libraries(LeveledListViewer
	${wxWidgets_LIBRARIES}
	${OPENGL_LIBRARIES}
	${GLEW_LIBRARIES}
	fsmp
	cbpc
	xml2
	z)

# Unit tests of the Leveled List Viewer's wx-free parts (CMake only, not the
# .vcxproj files): cmake --build Release --target LeveledListViewerTests,
# then ctest --test-dir Release.
enable_testing()
add_executable(LeveledListViewerTests
	tests/PlacementPlanTests.cpp
	tests/PlanOrderTests.cpp
	tests/PlanOutfitTests.cpp
	tests/WornPartitionsTests.cpp
	src/components/PlacementPlan.cpp
	src/components/PlanOrder.cpp
	src/components/PlanOutfit.cpp
	src/components/WornPartitions.cpp
	)
add_test(NAME LeveledListViewerTests COMMAND LeveledListViewerTests)
