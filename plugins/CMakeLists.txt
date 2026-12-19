# Example and first-party plugins. Only trees with a CMakeLists.txt are added.

option(VISE_BUILD_VFS_PLUGIN "Build the VISE loose-file VFS redirection plugin (vise-vfs.asi)" ON)
option(VISE_BUILD_MNK_PLUGIN "Build the VISE universal PC Mouse & Keyboard plugin (vise-mnk.asi)" ON)
option(VISE_BUILD_TEXTURES_PLUGIN "Build the VISE runtime texture-add plugin (vise-textures.asi)" ON)

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/hello-asi/CMakeLists.txt")
    add_subdirectory(hello-asi)
endif()

if(((WIN32 AND VISE_BUILD_MENU_PLUGIN) OR VISE_BUILD_HOSTS OR BUILD_TESTING) AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/vise-menu/CMakeLists.txt")
    add_subdirectory(vise-menu)
endif()

if(VISE_BUILD_VFS_PLUGIN AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/vise-vfs/CMakeLists.txt")
    add_subdirectory(vise-vfs)
endif()

if(VISE_BUILD_MNK_PLUGIN AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/vise-mnk/CMakeLists.txt")
    add_subdirectory(vise-mnk)
endif()

if(VISE_BUILD_TEXTURES_PLUGIN AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/vise-textures/CMakeLists.txt")
    add_subdirectory(vise-textures)
endif()
