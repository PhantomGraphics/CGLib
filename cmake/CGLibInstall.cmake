# CGLibInstall.cmake -- install rules, exported targets and package config for the
# CPU-only components (docs/standalone-repository-plan.md, PLAN_cglib_refactoring Phase 2).
#
# Included from the top-level CMakeLists.txt after every target is defined. Enabled by
# CGLIB_INSTALL (default ON only when CGLib is the top-level project, so Phantom's
# add_subdirectory(CGLib) is unaffected).
#
# Layout of an install prefix:
#   include/CGLib/<same relative paths as the source tree>   (headers only)
#   lib/<Component>Core.lib|.a
#   lib/cmake/CGLib/CGLibConfig.cmake, CGLibConfigVersion.cmake, CGLibTargets*.cmake
#
# Public headers keep the source tree's relative layout because they reach vendored
# headers by relative path (Math/Core/glm.h -> ../../ThirdParty/glm/glm/glm.hpp,
# Numerics/Converter.h -> ../ThirdParty/eigen-3.4.0/Eigen/Eigen). The install therefore
# bundles glm, nlohmann/json, Eigen and cgltf headers under include/CGLib/. CGLib's own
# LICENSE is installed under share/licenses/CGLib; the vendored libraries keep their
# license files next to their headers where upstream ships them.
#
# Targets are exported as CGLib::<Component> (Math, Graphics, ...) via EXPORT_NAME, the same
# names as the build-tree aliases. Of the Vulkan-dependent components only VulkanGraphics is
# exported so far (own CGLibVulkanTargets file, loaded when the component is requested).

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

# Split a target's include directories into BUILD_INTERFACE (source/shim path) and
# INSTALL_INTERFACE (path relative to the prefix). The shim root (REPO_ROOT) holds
# generated forwarding headers with absolute source paths; it must never be exported.
# With BUILD_ONLY_OUTSIDE (Vulkan targets) a directory that is not under the shim root or
# CGLIB_ROOT -- the system Vulkan SDK -- and vendored trees the public headers do not
# include are build-only; the package config supplies Vulkan::Headers instead.
function(cglib_split_include_dirs target)
    cmake_parse_arguments(A "BUILD_ONLY_OUTSIDE" "" "BUILD_ONLY_DIRS" ${ARGN})
    get_target_property(_incs ${target} INTERFACE_INCLUDE_DIRECTORIES)
    set(_new "")
    foreach(_inc IN LISTS _incs)
        if(_inc MATCHES "^\\$<")
            list(APPEND _new "${_inc}")
        elseif(_inc STREQUAL "${REPO_ROOT}")
            list(APPEND _new "$<BUILD_INTERFACE:${_inc}>" "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
        elseif(_inc STREQUAL "${CGLIB_ROOT}")
            list(APPEND _new "$<BUILD_INTERFACE:${_inc}>" "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/CGLib>")
        else()
            file(RELATIVE_PATH _rel "${CGLIB_ROOT}" "${_inc}")
            if(A_BUILD_ONLY_OUTSIDE AND (_rel MATCHES "^\\.\\." OR _inc IN_LIST A_BUILD_ONLY_DIRS))
                list(APPEND _new "$<BUILD_INTERFACE:${_inc}>")
            elseif(_rel MATCHES "^\\.\\.")
                message(FATAL_ERROR "CGLib install: ${target} exposes include dir outside the source tree: ${_inc}")
            else()
                list(APPEND _new "$<BUILD_INTERFACE:${_inc}>" "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/CGLib/${_rel}>")
            endif()
        endif()
    endforeach()
    set_property(TARGET ${target} PROPERTY INTERFACE_INCLUDE_DIRECTORIES "${_new}")
endfunction()

# component name = target name
set(_cglib_install_components
    Text=TextCore Math=MathCore Graphics=GraphicsCore Numerics=NumericsCore Space=SpaceCore
    Volume=VolumeCore File=FileCore Animation=AnimationCore
    GeometryNode=GeometryNodeCore MeshEdit=MeshEditCore PBR=PBRCore ShaderGraph=ShaderGraphCore Asset=AssetCore SceneRuntime=SceneRuntimeCore
    Gltf=GltfCore)

set(_cglib_install_targets "")
set(_cglib_install_component_names "")
foreach(_pair IN LISTS _cglib_install_components)
    string(REPLACE "=" ";" _pair "${_pair}")
    list(GET _pair 0 _name)
    list(GET _pair 1 _target)
    if(NOT TARGET ${_target})
        message(FATAL_ERROR "CGLib install: expected CPU target ${_target} is missing")
    endif()
    set_target_properties(${_target} PROPERTIES EXPORT_NAME ${_name})
    list(APPEND _cglib_install_targets ${_target})
    list(APPEND _cglib_install_component_names ${_name})

    if(_target STREQUAL "PBRCore")
        # The generated LightGlslSource.h dir is only included by .cpp files (ShaderGraph's SurfaceFragment, PBRTest): build-only.
        cglib_split_include_dirs(${_target} BUILD_ONLY_OUTSIDE BUILD_ONLY_DIRS ${CMAKE_BINARY_DIR}/_pbr_generated)
    else()
        cglib_split_include_dirs(${_target})
    endif()
endforeach()

install(TARGETS ${_cglib_install_targets} EXPORT CGLibTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})

install(EXPORT CGLibTargets
    NAMESPACE CGLib::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/CGLib)

# --- Vulkan components (separate export, loaded only when requested) ----------
# VulkanGraphics' public headers include only <vulkan/vulkan.h> (verified by the consumer's
# header check); glm and VulkanMemoryAllocator are implementation details. The package
# config therefore find_dependency()s Vulkan and links Vulkan::Headers.
set(_cglib_vulkan_components "")
if(TARGET VulkanGraphicsCore)
    set_target_properties(VulkanGraphicsCore PROPERTIES EXPORT_NAME VulkanGraphics)
    cglib_split_include_dirs(VulkanGraphicsCore BUILD_ONLY_OUTSIDE
        BUILD_ONLY_DIRS ${CGLIB_ROOT}/ThirdParty/glm ${CGLIB_ROOT}/ThirdParty/VulkanMemoryAllocator)
    install(TARGETS VulkanGraphicsCore EXPORT CGLibVulkanTargets ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
    install(EXPORT CGLibVulkanTargets NAMESPACE CGLib:: DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/CGLib)
    install(DIRECTORY ${CGLIB_ROOT}/VulkanGraphics/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/CGLib/VulkanGraphics
        FILES_MATCHING PATTERN "*.h" PATTERN "detail" EXCLUDE PATTERN "VulkanGraphicsTest" EXCLUDE)
    set(_cglib_vulkan_components VulkanGraphics)
endif()
set(CGLIB_PACKAGE_VULKAN_COMPONENTS "${_cglib_vulkan_components}")

# --- Headers -----------------------------------------------------------------
# Public API = headers of the exported components + the vendored headers they include.
# Tests, viewers, *.cpp and Vulkan-facing code are deliberately not installed.
set(_hdr_dest ${CMAKE_INSTALL_INCLUDEDIR}/CGLib)

foreach(_dir Util)
    install(DIRECTORY ${CGLIB_ROOT}/${_dir}/ DESTINATION ${_hdr_dest}/${_dir}
        FILES_MATCHING PATTERN "*.h" PATTERN "*.hpp" PATTERN "*.inl" PATTERN "*.hxx"
        PATTERN "pch.h" EXCLUDE)
endforeach()
foreach(_dir Text Math Graphics Numerics Space File Animation Volume GeometryNode MeshEdit PBR ShaderGraph AssetCore SceneRuntime)
    install(DIRECTORY ${CGLIB_ROOT}/${_dir}/Core/ DESTINATION ${_hdr_dest}/${_dir}/Core
        FILES_MATCHING PATTERN "*.h" PATTERN "*.hpp" PATTERN "*.inl" PATTERN "*.hxx"
        PATTERN "pch.h" EXCLUDE
        PATTERN "*Presenter.h" EXCLUDE)
endforeach()

# GeometryNode's public CPU water replay cache includes the reference solver, never Vulkan headers.
install(FILES
    ${CGLIB_ROOT}/Effects/WaterSurface/WaterReplayCache.h
    ${CGLIB_ROOT}/Effects/WaterSurface/WaterSurfaceReference.h
    DESTINATION ${_hdr_dest}/Effects/WaterSurface)

# GltfCore (CPU-only glTF evaluation, character pose and bake): its headers live in GltfRenderer/Gltf next to the Vulkan
# renderer's, which is not exported. The Gltf headers only reach Animation/Core, Graphics/Core and the vendored glm.
install(DIRECTORY ${CGLIB_ROOT}/GltfRenderer/Gltf/ DESTINATION ${_hdr_dest}/GltfRenderer/Gltf
    FILES_MATCHING PATTERN "*.h")

# PBR/Core/GltfLight.h exposes the CPU-only glTF light description. Ship that
# dependency without exporting the Vulkan renderer component.
install(FILES ${CGLIB_ROOT}/GltfRenderer/Renderer/LightEntry.h
        DESTINATION ${_hdr_dest}/GltfRenderer/Renderer)
# Vendored header-only dependencies reached by relative or <angle> includes.
install(DIRECTORY ${CGLIB_ROOT}/ThirdParty/glm/glm DESTINATION ${_hdr_dest}/ThirdParty/glm)
install(DIRECTORY ${CGLIB_ROOT}/ThirdParty/nlohmann DESTINATION ${_hdr_dest}/ThirdParty)
install(DIRECTORY ${CGLIB_ROOT}/Numerics/ThirdParty/eigen-3.4.0/Eigen
        DESTINATION ${_hdr_dest}/Numerics/ThirdParty/eigen-3.4.0)
install(DIRECTORY ${CGLIB_ROOT}/File/ThirdParty/cgltf DESTINATION ${_hdr_dest}/File/ThirdParty
        FILES_MATCHING PATTERN "*.h")

install(FILES ${CGLIB_ROOT}/LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/CGLib)
# Public third-party dependencies ship their license texts (docs/third-party.md).
install(FILES ${CGLIB_ROOT}/ThirdParty/glm/copying.txt
        DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/CGLib/glm)
file(GLOB _eigen_licenses ${CGLIB_ROOT}/Numerics/ThirdParty/eigen-3.4.0/COPYING.*)
install(FILES ${_eigen_licenses} DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/CGLib/eigen)
install(FILES ${CGLIB_ROOT}/docs/third-party.md DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/CGLib)

# --- Package config ----------------------------------------------------------
set(CGLIB_PACKAGE_COMPONENTS "${_cglib_install_component_names}")
set(CGLIB_PACKAGE_NEEDS_OPENMP OFF)
get_target_property(_space_libs SpaceCore INTERFACE_LINK_LIBRARIES)
if(_space_libs MATCHES "OpenMP")
    set(CGLIB_PACKAGE_NEEDS_OPENMP ON)
endif()

configure_package_config_file(
    ${CGLIB_ROOT}/cmake/CGLibConfig.cmake.in
    ${CMAKE_BINARY_DIR}/CGLibConfig.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/CGLib)
write_basic_package_version_file(
    ${CMAKE_BINARY_DIR}/CGLibConfigVersion.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion)
install(FILES ${CMAKE_BINARY_DIR}/CGLibConfig.cmake ${CMAKE_BINARY_DIR}/CGLibConfigVersion.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/CGLib)

install(DIRECTORY ${CGLIB_ROOT}/Math/Fractal/ DESTINATION ${_hdr_dest}/Math/Fractal FILES_MATCHING PATTERN "*.h")
install(DIRECTORY ${CGLIB_ROOT}/Math/Noise/ DESTINATION ${_hdr_dest}/Math/Noise FILES_MATCHING PATTERN "*.h")
