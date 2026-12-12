@echo off
"%VULKAN_SDK%\Bin\glslc.exe" "%~dp0annotation.vert" -o "%~dp0annotation.vert.spv" || exit /b 1
"%VULKAN_SDK%\Bin\glslc.exe" "%~dp0annotation.frag" -o "%~dp0annotation.frag.spv" || exit /b 1
